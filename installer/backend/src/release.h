/* 安装文件：boot.img 的体检、发版校验清单（install-artifacts.sha256）、super 等 sparse 镜像（可带 zstd）的流式展开。
 * Windows 与 Linux 共用，平台只提供"读文件"与"写到盘上"两个回调。 */
#ifndef GK3W_RELEASE_H
#define GK3W_RELEASE_H

#include <stddef.h>
#include <stdint.h>

#include "gk3core.h"
#include "proto.h"
#include "s1sel.h"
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
 * bad-pe（不是 ARM64 的 EFI 程序）、no-marker（没有这一版第一级认得的标记，第二级比这一版旧或不是 gk3boot）、
 * newer-abi（PE 里的标记是 "gk3boot-second s1abi=<N> "、N 大于 GK3_S1_ABI：第二级要更新的第一级，即更新的安装器）。
 * abi（可为 NULL）：newer-abi 时写 N（同一段里有几处时取最大的），否则写 0 */
const char *gk3w_s2_check(const gk3_bootimg *b, const uint8_t *s, char *ver, unsigned *abi);
/* 安装时（apply、写入安装介质）gk3w_s2_check 不通过：why 为 newer-abi（abi 不为 0）时报 ERR bootimg-newer-gk3boot
 * why=newer-abi abi=<N>，否则报 ERR bootimg-no-gk3boot why=<原因>；touched 照 t。返回 -1 */
int gk3w_s2_fail(const char *why, unsigned abi, gk3w_touched t);

/* 读整块盘：off 起 len 字节到 buf（off 与 len 是 4096 的倍数加上分区的起点，buf 按 4096 对齐），0 成功 */
typedef int (*gk3w_disk_read_fn)(void *ctx, uint64_t off, void *buf, size_t len);
/* 盘上一个 boot 分区（起点 base、大小 bytes 字节）里的第二级：读头（前 4 KiB）按分区大小解析，再读 second 段。返回值与
 * ver、abi 同 gk3w_s2_check，另有 header（头解析不了）、read（读不了）与 nomem */
const char *gk3w_s2_check_part(gk3w_disk_read_fn rd, void *ctx, uint64_t base, uint64_t bytes, char *ver, unsigned *abi);

/* 只换启动管理器（也用来修复引导）之前：换上第一级之后，它开机时会不会启动 Android */
typedef struct {
    const char *why[2];                     /* boot_a、boot_b 的 gk3w_s2_check_part：NULL = 有第二级，版本串在 ver[k] */
    char ver[2][GK3_S2_VER_MAX + 1];
    unsigned abi[2];                        /* why[k] 为 newer-abi 时第二级要的第一级 ABI，否则为 0 */
    const char *misc_why;                   /* NULL = 读到了 misc 的前 64 KiB；small（misc 不到 64 KiB）、read、nomem */
    gk3w_s1_result s1;                      /* 第一级的求值（misc_why 为 NULL 时才有） */
} gk3w_s1_check;
/* 读 misc 的前 64 KiB（起点 misc_base，分区 misc_bytes 字节）与 boot_a、boot_b（起点 base[k]、大小 bytes[k] 字节）里的
 * 第二级，按第一级的规则求值（s1sel.h 的 gk3w_s1_eval），结果写进 *out，每一槽、BCAB 与第一级会怎么做都记进日志（log）。
 * 只有一槽带着第二级时，第一级要能选中这一槽：BCAB 里它不可启动时，第一级把另一槽标为不可启动之后就没有可启动的槽
 * （noslot），只为执行端加载第二级，Android 不启动（例如 OTA 下载中断：update_engine 开始下载时已把目标槽标为不可启动，
 * 目标槽的 boot 镜像却已是新的）。
 * 第一级会启动 Android（gk3w_s1_boots_android）时返回 0；否则报 ERR boot-no-gk3boot（touched 照 t）返回 -1：
 *   两槽都没有第二级：boot_a=<原因> boot_b=<原因>；
 *   有一槽带着、但第一级不会启动 Android：boot_a=、boot_b=（有第二级的写 ok）与 sel=<noslot|merging>；
 *   读不了 misc：boot_a=、boot_b= 与 misc=<原因>（第一级读不了 misc 时同样走终止路径）。
 * 有一槽的第二级要更新的第一级（newer-abi）时，把它当作可用再求一次（更新的安装器的第一级）：那样会启动 Android 而这一版
 * 不会，或者那样启动的是较新的那一槽、这一版却启动另一槽（换上这一版的第一级会把较新的槽标为不可启动、退回旧槽），
 * 都报 ERR bootimg-newer-gk3boot why=newer-abi abi=<N>（N 取两槽中最大的）与 boot_a=、boot_b=。两次启动的是同一槽时
 * 照常往下走 */
int gk3w_s1_check_disk(gk3w_disk_read_fn rd, void *ctx, uint64_t misc_base, uint64_t misc_bytes, const uint64_t base[2],
                       const uint64_t bytes[2], void (*log)(const char *fmt, ...), gk3w_touched t, gk3w_s1_check *out);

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
