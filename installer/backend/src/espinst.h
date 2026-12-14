/* 往 ESP 上装新布局（安装 apply、只换启动管理器 bootmgr、写入本机磁盘的安装介质 media）：两个后端共用的步骤与判定。
 * 文件操作由平台给出（gk3w_efs：Linux 是挂载点上的 POSIX 调用，Windows 是卷路径上的 Win32 调用），挂载、卸下重挂
 * 比对与 EFI 变量各自做。
 *
 * 用法：填好 gk3w_ei 的输入 → gk3w_ei_scan（只读：判定、要留的原件、清理清单、空间）→ 调用方做空间（gk3w_ei_space）、
 * BitLocker、休眠等检查 → 动盘之后 gk3w_ei_run（失败时报 ERR touched=yes）。
 *
 * 测试：环境变量 GK3_TEST_ESP_STOP=<步骤名> 让 gk3w_ei_run 做完这一步就停下（ERR code=test-stop），容器测试据此检查
 * 每一步之后断电的情形。步骤名见 espinst.c 的 gk3w_ei_run（安装为 apply-*，bootmgr 为 bootmgr-*）。 */
#ifndef GK3W_ESPINST_H
#define GK3W_ESPINST_H

#include <stddef.h>
#include <stdint.h>

#include "esp.h"
#include "proto.h"

#define GK3W_REL_MAX 256

/* 平台的文件操作。rel 是相对根（ESP 的挂载点或卷，或 --visor / --gk3boot 的目录）、以 / 分隔的路径，"" 是根 */
typedef struct {
    void *ctx;
    /* 整个读进内存（malloc，调用方 free）。0 读到；1 不存在；-1 出错（含超过 max） */
    int (*read)(void *ctx, const char *rel, uint8_t **data, size_t *len, size_t max);
    /* 0 不存在；1 文件；2 目录；-1 出错 */
    int (*kind)(void *ctx, const char *rel);
    /* 文件大小；不存在或不是文件返回 -1 */
    int64_t (*size)(void *ctx, const char *rel);
    /* 目录里的每一项（不含 . 与 ..）调一次 cb；目录不存在算空。cb 返回非 0 时停下并返回它；出错返回 -1 */
    int (*list)(void *ctx, const char *rel, int (*cb)(void *arg, const char *name, int is_dir), void *arg);
    /* 建好上级目录，截断写入并刷到介质（Windows 另读回比对）。0 / -1 */
    int (*write)(void *ctx, const char *rel, const uint8_t *data, size_t len);
    /* 写 <rel>.tmp 再改名覆盖 <rel>：掉电时 <rel> 要么是旧的、要么是完整的新文件。0 / -1 */
    int (*replace)(void *ctx, const char *rel, const uint8_t *data, size_t len);
    /* 改名，覆盖已有的 to。0 / -1 */
    int (*rename)(void *ctx, const char *from, const char *to);
    /* 删文件 / 删整个目录；本来就没有算成功。0 / -1 */
    int (*remove)(void *ctx, const char *rel);
    int (*rmtree)(void *ctx, const char *rel);
    /* 把这个文件系统上已做的改动全部写到介质，删除与改名的目录项、FAT 也在内（Linux：挂载点上的 syncfs；Windows：
     * 所在卷的句柄上 FlushFileBuffers）。write 与 replace 各自只刷到写的文件与它所在的目录。0 / -1 */
    int (*flush)(void *ctx);
    /* 可用空间（KiB）；读不了返回 -1 */
    int64_t (*free_kib)(void *ctx);
    /* 报 ERR code=<code>（带 rel 与上一次失败的平台错误码）与一行 !! human。返回 -1 */
    int (*fail)(void *ctx, gk3w_touched t, const char *code, const char *rel, const char *human);
    /* stderr 上给人看的日志 */
    void (*log)(const char *fmt, ...);
} gk3w_efs;

/* ESP 上的一个文件（rel 相对 EFI/visor/ 或 ESP 根，见用处） */
typedef struct {
    char rel[GK3W_REL_MAX];
    const uint8_t *data;
    size_t len;
} gk3w_efile;

/* 要装的东西：随程序分发的 Visor、gk3boot 与 systemd-boot */
typedef struct {
    uint8_t *visor;             /* visor_aa64.efi */
    size_t visor_len;
    gk3w_efile *assets;         /* icons/ 下的 .png 与 logo.png（rel 相对 EFI/visor/，data 归本结构） */
    size_t n_assets;
    char ver[64];               /* 安装器锁定的 gk3boot 版本 = 版本目录名 */
    uint8_t *s2, *s1, *fb;      /* 第二级 gk3boot.efi、第一级 gk3boot-stage1.efi、执行端 fastboot.img */
    size_t s2_len, s1_len, fb_len;
    uint8_t *sd;                /* 随带的 systemd-boot：只用来判定回落路径上的 systemd-boot 是不是我们的 */
    size_t sd_len;
} gk3w_bootset;

/* 读 --visor DIR：visor_aa64.efi（PE、带 VISORFT1{ 标记）、icons/ 下的 .png（至少一个）、logo.png（壁纸不装）。
 * 读 --gk3boot DIR：version（合 gk3_s2_ver_ok）、gk3boot.efi（PE、带 gk3.s1abi=、androidboot.gk3boot.s1 与
 * gk3boot-<version>）、gk3boot-stage1.efi（PE、带 "gk3boot-stage1 <version>"）、fastboot.img（非空）。
 * 失败已报 ERR（code=visor-missing / gk3boot-missing，touched 照 t），返回 -1 */
int gk3w_bootset_visor(gk3w_bootset *b, const gk3w_efs *dir, gk3w_touched t);
int gk3w_bootset_gk3boot(gk3w_bootset *b, const gk3w_efs *dir, gk3w_touched t);
void gk3w_bootset_free(gk3w_bootset *b);

/* ESP 上有没有 Android：旧布局的条目（loader/entries 里名字含 -android- 的 .conf）、新布局的 gk3-android.conf 或第一级
 * EFI/gk3boot/gk3boot.efi。1 有、0 没有、-1 读不了 */
int gk3w_esp_android(const gk3w_efs *fs);

/* 回落路径 EFI/BOOT/BOOTAA64.EFI 现在是什么。写入本机磁盘的安装介质（media）在已有 Android 的盘上据此判断：外层启动管理器
 * 不在了，写出的安装器分区也启动不了 */
typedef enum {
    GK3W_FBS_MISSING = 0,       /* 不存在或是空文件 */
    GK3W_FBS_WINDOWS,           /* Windows 启动管理器（版本资源，或与 EFI/Microsoft/Boot/bootmgfw.efi 字节相同）：Windows 修复
                                 * 引导、bcdboot 之后就是这样，它不读 BLS 条目 */
    GK3W_FBS_OURS,              /* Visor 或 systemd-boot：都读 loader/entries（含 XBOOTLDR 上的） */
    GK3W_FBS_OTHER,             /* 别的引导程序 */
} gk3w_fallback_state;
/* 读不了返回 -1 */
int gk3w_esp_fallback_state(const gk3w_efs *fs);

typedef enum {
    GK3W_EI_APPLY = 0,          /* 安装 */
    GK3W_EI_BOOTMGR,            /* 只换启动管理器，也用来修复引导：沿用原来的默认项、留下待生效的 gk3boot 更新 */
    GK3W_EI_MEDIA,              /* 写入本机磁盘的安装器分区、ESP 上还没有 Android：Visor、资源、boot.conf (c) */
} gk3w_ei_mode;

typedef enum {
    GK3W_EI_ALL = 0,
    GK3W_EI_VISOR_FIRST,        /* 整盘清空且保留安装器分区：新 ESP 先写 Visor、它的资源与 boot.conf */
    GK3W_EI_REST,               /* 之后再写其余各步（清理、备份、版本目录、第一级、current、gk3-android.conf） */
} gk3w_ei_part;

typedef struct {
    /* ── 输入 ── */
    gk3w_ei_mode mode;
    const gk3w_bootset *bs;
    char mid[33];               /* 本机的 machine-id 目录（清理直连条目）；不知道时为空串 */
    int default_windows;        /* boot.conf 默认 Windows 启动管理器（apply 的 --default-os windows） */
    int fresh;                  /* 刚格式化的 ESP（整盘清空）：没有要清理与备份的，boot.conf 一律按只有 Android */
    /* bootmgr：读到的 LoaderEntryDefault（判定原来的默认项）。var_default_known = 0：读不了 EFI 变量（VHD 测试、
     * Live 内核带 efi=noruntime），只看 ESP 上的配置；= 1 时 var_default 是它的值，空串 = 不存在 */
    int var_default_known;
    char var_default[256];

    /* ── gk3w_ei_scan 的结果 ── */
    int windows;                /* EFI/Microsoft/Boot/bootmgfw.efi 在 */
    unsigned foreign;           /* 别的系统的启动条目与 EFI/Linux 下 UKI 的个数（gk3w_esp_others） */
    int android;                /* ESP 上已有 Android（gk3w_esp_android 的规则） */
    int has_fallback;           /* EFI/BOOT/BOOTAA64.EFI 在 */
    int aa_change;              /* 回落路径要换成 Visor（现在不在、或字节不同） */
    int drop_timeout;           /* 写完 ESP 之后删 LoaderConfigTimeout：回落路径要换成 Visor，而原来的不是 Visor */
    uint8_t *fb_orig;           /* 要留成 EFI/BOOT/BOOTAA64.EFI.before-gaokun3 的原件（NULL = 不用留） */
    size_t fb_orig_len;
    uint8_t *bc_orig;           /* 要留成 EFI/visor/boot.conf.before-gaokun3 的原件 */
    size_t bc_orig_len;
    const char *boot_conf;      /* 要写的 boot.conf 正文 */
    char boot_conf_buf[192];    /* bootmgr 写的 boot.conf（boot_conf 指向它） */
    char default_id[GK3W_ID_MAX + 1]; /* bootmgr：boot.conf 的 default=（沿用原来的默认项） */
    int drop_var_default;       /* bootmgr：删 LoaderEntryDefault —— 它是 systemd-boot 下的默认项，意思已写进 boot.conf */
    int bc_early;               /* bootmgr：已有的 boot.conf 是我们写的、已经过时，删除旧条目之前先写 boot.conf */
    char keep[64];              /* 留下并写进 current 的版本目录 */
    char trial_keep[64];        /* bootmgr：留下的待生效的 gk3boot 更新（登记文件所指的版本）；空串 = 没有，登记文件照删 */
    int write_ver;              /* 要写 EFI/gk3boot/<keep>/ */
    int64_t need_kib;           /* 这次要多占的空间（同名文件只算变大的部分，含 256 KiB 余量，不扣要删的） */
    /* 清理清单（相对 ESP 根）：改名停用的条目、要删的文件、要删的目录 */
    char (*dis)[GK3W_REL_MAX];
    size_t n_dis;
    char (*del)[GK3W_REL_MAX];
    size_t n_del;
    char (*rmd)[GK3W_REL_MAX];
    size_t n_rmd;

    /* ── gk3w_ei_run 写过的文件（rel 相对 ESP 根）：Linux 卸下重挂后据此逐个比对 ── */
    char current_text[80];      /* 写进 current 的内容（written 里的一项指着它） */
    gk3w_efile *written;
    size_t n_written, cap_written;
    size_t cap_dis, cap_del, cap_rmd;
} gk3w_ei;

/* 只读：判定与清单。失败已报 ERR（touched 照 t：整盘清空时 ESP 是动盘之后才建的），返回 -1 */
int gk3w_ei_scan(gk3w_ei *e, const gk3w_efs *fs, gk3w_touched t);
/* 空间检查（gk3w_esp_space_check）：不够时报 ERR（code 与 size_mib / min_mib / need_mib / free_mib / left_mib，
 * touched 照 t），返回 -1。reinstall：已是我们的 ESP（重新安装、只换启动管理器） */
int gk3w_ei_space(const gk3w_ei *e, const gk3w_efs *fs, uint64_t esp_size_mib, int reinstall, gk3w_touched t);
/* 写。清理旧布局的删除之后与全部写完之后各把 ESP 整个写到介质一次（fs->flush）。失败已报 ERR（touched=yes），返回 -1 */
int gk3w_ei_run(gk3w_ei *e, const gk3w_efs *fs, gk3w_ei_part part);
void gk3w_ei_free(gk3w_ei *e);

#endif
