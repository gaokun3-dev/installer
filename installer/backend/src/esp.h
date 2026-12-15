/* ESP 上要写的东西：Android 的启动条目、Visor 的 boot.conf，哪些文件、条目与变量值算我们的，回落路径怎么留怎么还，
 * 以及空间检查。LiveCD（gk3l）与 Windows 安装器（gk3w）共用：写出的内容逐字节相同，判定的规则与算式也相同。
 *
 * 新布局（启动链改造之后）：
 *   EFI/BOOT/BOOTAA64.EFI            Visor（外层启动管理器；原件留成 .before-gaokun3）
 *   EFI/visor/boot.conf              我们的 boot.conf（gk3w_boot_conf_parse 认的格式）；EFI/visor/ 下另有 Visor 的图标与标志
 *   loader/entries/gk3-android.conf  gk3w_android_entry：经第一级启动 Android 的唯一条目
 *   EFI/gk3boot/gk3boot.efi          第一级（固定路径）。第二级（连同执行端）随 ROM 放在 boot_a、boot_b 镜像的 second 段里，
 *                                    不在 ESP 上；ROM v1.0.0 的版本目录 EFI/gk3boot/<版本>/ 清理时删掉
 * loader/loader.conf 与 EFI/systemd/ 不再写。清理旧布局时同 HAL 的迁移清理，删条目之前把以前装过的 loader.conf 里我们写的
 * default 行改成 default gk3-android.conf，删完之后再删掉这一行（gk3w_loader_conf_edit），其余字节不动；EFI/systemd/
 * 原样留着。 */
#ifndef GK3W_ESP_H
#define GK3W_ESP_H

#include <stddef.h>
#include <stdint.h>

/* 空闲下限：新装 32 MiB，重新安装（已是我们的 ESP，覆盖的多是自己的文件）16 MiB */
#define GK3W_ESP_NEED_MIB 32u
#define GK3W_ESP_REINSTALL_NEED_MIB 16u
/* 分区下限：重装 Windows 得到的 100 MiB ESP 不装（固件更新所需的空间上机确认之前不改） */
#define GK3W_ESP_MIN_SIZE_MIB 200u
/* 装完之后留给 Android 的余量：第一级的 ABI 变了时，OTA 的 postinstall 先把新的第一级写成 .new 再换掉旧的，换的时候两份
 * 同时在；第二级遇到异常时把日志写进 EFI/gk3boot/log/（每份不超过 256 KiB） */
#define GK3W_ESP_OTA_NEED_KIB 2048u
/* 扣掉 GK3W_ESP_OTA_NEED_KIB 后，给 Windows 更新与固件更新留的空间 */
#define GK3W_ESP_WIN_RESERVE_KIB 32768u

/* ── 我们写的文本 ── */

#define GK3W_ANDROID_ENTRY_REL "loader/entries/gk3-android.conf"
/* loader/entries/gk3-android.conf 的全文（71 字节）。Visor 下条目 ID 是 gk3-android，systemd-boot 下是 gk3-android.conf；
 * sort-key 0gk3 排在字母开头的之前，systemd-boot 没有可匹配的 default 时它就是默认项 */
extern const char gk3w_android_entry[];

#define GK3W_BOOT_CONF_REL "EFI/visor/boot.conf"
/* Visor 下的条目 ID：Android（gk3-android.conf 去掉 .conf）与 Windows 启动管理器（标题 "Windows Boot Manager"） */
#define GK3W_ID_ANDROID "gk3-android"
#define GK3W_ID_WINDOWS "windows-boot-manager"
#define GK3W_ID_MAX 64
/* 我们的 boot.conf 恰好四行（LF）：标题行 "# gaokun3: written once by the installer; Android does not change this file."、
 * selfheal=0、autoboot=0 或 1、default=<条目 ID>。只写这三个键，其余用 Visor 的缺省值。autoboot=0 显示菜单并倒计时，
 * =1 不显示（按住音量键才显示）。default= 按条目 ID（Visor fork 新增的读法），可以是任何条目，不只 Android 与 Windows。 */
/* 安装（apply）与写入本机磁盘的安装介质（media）用的三种正文。others：目标 ESP 上还有其他系统（gk3w_esp_others；
 * 整盘清空出来的新 ESP 一律为 0）；default_windows：默认项是 Windows 启动管理器（--default-os windows，以及只写入了
 * 安装器分区、还没有 Android 的 ESP） */
const char *gk3w_boot_conf(int others, int default_windows);
/* 能不能写进 default=：1–64 个 [A-Za-z0-9._+@~-]，而且不全是数字（Visor 把纯数字当作条目序号） */
int gk3w_boot_conf_id_ok(const char *id);
/* 按上面的格式写一份 boot.conf 到 out（带结尾 NUL）。返回长度；id 不合 gk3w_boot_conf_id_ok 或放不下返回 -1 */
int gk3w_boot_conf_make(char *out, size_t cap, int autoboot, const char *id);
/* 这份 boot.conf 是不是我们写的（恰好是上面的格式，不多一个字节；只有结尾的 LF 可以没有：用户在别的编辑器里改过、
 * 去掉了最后的换行，Visor 照样读）。是就返回 1，autoboot 与 id（GK3W_ID_MAX + 1 字节）可为 NULL；不是返回 0 */
int gk3w_boot_conf_parse(const uint8_t *b, size_t n, int *autoboot, char *id);
/* 这份 boot.conf 是我们写的：不当成原件留备份，卸载时可以删（gk3w_boot_conf_parse） */
int gk3w_is_our_boot_conf(const uint8_t *b, size_t n);
/* 这份 boot.conf 是没写完的我们的：空文件，固定开头（到 default= 为止）的严格前缀，或 default= 之后只有 gk3-android、
 * windows-boot-manager 的严格前缀（以前的开发版本就地写入时断电留下的；现在写 .tmp 再改名，它们也只写过这两个 ID）。
 * 安装时同样不当成原件留备份，直接写成完整的；它的 default= 只写了一半，不能拿来用。ID 完整、只缺结尾 LF 的不算 */
int gk3w_is_partial_boot_conf(const uint8_t *b, size_t n);
/* 任何一份 boot.conf（我们的或用户自己的）里 default= 的值，按 Visor 的读法（Visor 的 src/config/config.c、
 * config_util.c）：去掉 UTF-8 的 BOM，UTF-16LE（FF FE 开头，或没有 BOM 而第二个字节是 0）照样读，读到第一个 NUL 为止；
 * 按 LF 分行、每行在第一个 CR 处截断，行去掉首尾空白与包住整行的双引号，# 开头的行不算，key=value（键同样去掉首尾空白
 * 与引号），值里引号之外、空白之后的 # 起是注释，去掉首尾空白与成对的双引号，后出现的算数。
 * 值合 gk3w_boot_conf_id_ok 时拷进 id（GK3W_ID_MAX + 1 字节）返回 1；没有，或是纯数字的序号、带别的字符时返回 0 */
int gk3w_boot_conf_default(const uint8_t *b, size_t n, char *id);

/* systemd-boot 的 loader/loader.conf 里 default 的值，按 systemd-boot 的读法（sd 的 line_get_key_value 与
 * config_defaults_load_from_file）：读到第一个 NUL 为止，行以 LF 或 CR 结束，去掉两头的空格与制表符，# 开头的行不算，
 * 键与值以空白分开（只有键的行不算），值以引号开头、行以同一种引号（双引号或单引号）结尾时去掉这一对；@ 开头的值只认
 * @saved（不分大小写），别的忽略；后出现的算数。有就拷进 out 返回 1，没有（或值是空的）返回 0 */
int gk3w_loader_conf_default(const uint8_t *b, size_t n, char *out, size_t cap);

/* bootmgr 换成 Visor 时，systemd-boot 下的默认项（LoaderEntryDefault 或 loader.conf 的 default）在 Visor 下是哪个条目：
 *   auto-windows、gk3-windows.conf、windows-boot-manager → GK3W_ID_WINDOWS，返回 1；
 *   gk3w_our_var_value 认得的（我们的 Android 条目名与通配、以及别的我们写的条目）→ GK3W_ID_ANDROID，返回 1；
 *   <名字>.conf 或 <名字>（名字合 gk3w_boot_conf_id_ok）→ 拷进 out 返回 2：别的系统的 BLS 条目，Visor 下的 ID 是去掉 .conf
 *   的文件名，调用方要确认 loader/entries 里还有这个条目；
 *   其余（别的 auto-*、通配、序号、带别的字符）→ 返回 0，没有对应的条目。out 为 GK3W_ID_MAX + 1 字节 */
int gk3w_default_from_sd(const char *v, char *out);

/* 旧版安装器写的 loader.conf（我们的；新版不再写它的正文，清理旧布局时只改、删其中我们的 default 行，这里只用来认） */
int gk3w_is_our_loader_conf(const uint8_t *b, size_t n);

/* ── 名字与值 ── */

/* mid 是不是 32 位小写十六进制（ESP 根目录下 <machine-id>/ 的名字） */
int gk3w_is_machine_id(const char *s);

/* loader/entries 里的这个文件名是不是我们写的：
 * gaokun3-live[-N]、gk3*（gk3-android.conf、旧的统一启动入口与双系统的 gk3-windows.conf）、<mid>-android|rescue|recovery[-a|-b]；
 * 可带启动计数后缀 +N[-M]、可带 .disabled；ASCII 不分大小写。 */
int gk3w_our_entry_name(const char *name);

/* loader/entries 里这个文件是不是别的系统的启动条目（gk3w_esp_others 与卸载都用）：.conf 结尾、不是我们的 */
int gk3w_foreign_entry_name(const char *name);

/* 目标 ESP 上还有没有其他系统：Windows 启动管理器在，或者有别的系统的启动条目（foreign_entries），
 * 或者 EFI/Linux 下有 .efi（uki）。删掉我们自己的东西之后再算；安装器分区（XBOOTLDR）不在 ESP 上，不算 */
int gk3w_esp_others(int bootmgfw, unsigned foreign_entries, unsigned uki);

/* 清理旧布局时（安装与 bootmgr）loader/entries 里的这个文件怎么办。规则同 ROM 的 boot_control HAL 在迁移清理里删的条目
 * （Gk3Boot.cpp 的 OldEntries），安装器清理过的 ESP 与 OTA 之后 HAL 清理过的相同：每个 machine-id 一样对待，不分哪一个
 * 是本机的；名字按字节比（ROM v1.0.0 与以前的安装器写的名字都是小写）。删的是
 *   - ROM v1.0.0 的 HAL 与 postinstall 写的 gk3boot-android-<a|b>*.conf、gk3prev-android-<a|b>*.conf、gk3boot-tools.conf
 *     与 gk3boot-android-<a|b>.conf.staged；
 *   - 改名停用过的直连条目 <mid>-android-<a|b>.conf.disabled；
 *   - 以前的安装器写的直连条目 <mid>-android-<a|b>.conf，linux 行恰为 /<mid>/android/slot_<a|b>/Image（改过的是用户的，留着）；
 *   - 救援条目 <mid>-rescue.conf、<mid>-rescue-b.conf（linux 行在 /<mid>/android/ 下，options 行带
 *     gk3.squash=/gaokun3/rescue.squashfs）与 recovery 条目 <mid>-recovery-<a|b>.conf（linux 行在 /<mid>/android/ 下）。
 * 后三种要看正文：conf 为 NULL 时对这几种名字返回 GK3W_ENT_READ，调用方读出正文（n 字节）再问一次；读不了就留着（同 HAL）。
 * 其余的（gk3-android.conf、LiveCD 的条目、gk3probe 的条目、别的系统的条目、不是条目的文件）不动 */
typedef enum {
    GK3W_ENT_KEEP = 0,
    GK3W_ENT_DELETE,
    GK3W_ENT_READ,              /* 要看正文才能定（只在 conf 为 NULL 时返回） */
} gk3w_entry_action;
gk3w_entry_action gk3w_entry_cleanup(const char *name, const uint8_t *conf, size_t n);

/* 清理旧布局时（安装与 bootmgr）怎么改 loader/loader.conf 里我们写的 default 行，规则同 HAL 的迁移清理（Gk3Boot.cpp 的
 * EditDefaultLine）。按 LF 分行（每行连同它的 LF），去掉首尾的空白（C locale 的 isspace：空格、\t、\n、\v、\f、\r）
 * 之后看整行：
 *   retarget 为 1（删条目之前）："default *-android-a.conf" 或 "default *-android-b.conf"（以前的安装器与 ROM v1.0.0 的
 *     HAL 写的）换成 "default gk3-android.conf"，只换这段文字，行首行尾的空白与换行原样；
 *   retarget 为 0（条目与目录都删完、写到盘上之后）：这两种行与 "default gk3-android.conf" 整行删掉。
 * 其余字节原样留下：CRLF、注释掉的 default 行、用户自己的 default 行（例如 default my-android-a.conf、default arch.conf）
 * 都不动。分两步是因为外层可能还是 systemd-boot：先删这一行，没有 default 时它取排序最前的条目，同一 sort-key 里带
 * version 行的排在前面，还没删的旧入口条目（0gk3、version 行、efi 指向 ROM v1.0.0 的 gk3boot）就排在 gk3-android.conf
 * 之前；先删条目、留着这一行，它又可能命中没删到的直连条目。改成 default gk3-android.conf 之后，每一步断电外层都经
 * gk3-android.conf 启动。
 * 结果写进 out（至少 n 字节：换成的文字与原来的一样长；为 NULL 时只数），长度写进 *out_len（可为 NULL）。返回改过或
 * 删掉的行数 */
size_t gk3w_loader_conf_edit(const uint8_t *b, size_t n, int retarget, uint8_t *out, size_t *out_len);

/* 启动条目的正文里有没有引用 path（以 / 开头、以 / 结尾的目录，如 "/<machine-id>/android/"）：条目里任何地方出现都算，
 * 反斜杠按斜杠算、连续的斜杠算一个（同 systemd-boot 的 convert_efi_path）、"/./" 算一个斜杠，不带开头的斜杠也算
 * （systemd-boot 与 Visor 都按 ESP 的根目录打开这样的路径），ASCII 不分大小写；与 HAL 迁移清理的判断相同，多算只会多留一个
 * 目录。清理旧布局时，留下的条目（用户自己的、测试工具写的）引用的目录不删。1 引用了；0 没有；-1 内存不足、判断不了 */
int gk3w_entry_refs_path(const uint8_t *conf, size_t n, const char *path);
/* 同上，path 为 "/EFI/gk3boot/<dir>/"：用户自己的条目引用的以前的版本目录不删。dir 太长、拼不成路径时按引用了算 */
int gk3w_entry_refs_dir(const uint8_t *conf, size_t n, const char *dir);

/* 共用 ESP 上卸载时，这个 Loader 变量值算不算我们写的：auto-windows、gk3-windows.conf、gk3-android（Visor 下的 ID），
 * 指向某个槽的 *-android-<a|b>.conf，或 gk3w_our_entry_name 认得的条目名（含 gk3-android.conf） */
int gk3w_our_var_value(const char *v);

/* bootmgr 写完 ESP 之后删不删这个 LoaderEntryOneShot：gk3w_our_var_value 认得、又不是 gk3-android 的才删。gk3-android 是
 * 安装器装完写的（第一次开机进 Android）或 Android 在必须交给 gk3boot 的重启之前写的，都是留给下一次开机的 */
int gk3w_our_stale_oneshot(const char *v);

/* ── 引导程序 ── */

/* 这个 EFI 程序是不是 Windows 启动管理器：PE 版本资源里 CompanyName 为 "Microsoft Corporation"、FileDescription 为
 * "Boot Manager"（bootmgfw.efi 的版本信息）。不能只找 UTF-16 的 "Windows Boot Manager"：systemd-boot 里也有这串
 * （auto-windows 菜单项的标题）。 */
int gk3w_is_windows_boot_manager(const uint8_t *b, size_t n);
/* 这个 EFI 程序是不是 systemd-boot：带 "#### LoaderInfo: systemd-boot "（systemd-boot 自己留的版本标记） */
int gk3w_is_systemd_boot(const uint8_t *b, size_t n);
/* 这个 EFI 程序是不是 Visor：带 Visor 的构建清单标记 "VISORFT1{" */
int gk3w_is_visor(const uint8_t *b, size_t n);

/* 卸载时回落路径 EFI/BOOT/BOOTAA64.EFI 怎么办（判断表见 src/win/uninstall.c 开头的 1a–1d）。systemd-boot 与 Visor
 * 一样算我们装的启动管理器。cur = 现在的回落文件，w = EFI/Microsoft/Boot/bootmgfw.efi，bak = BOOTAA64.EFI.before-gaokun3；
 * 不存在的给 NULL。 */
typedef enum {
    GK3W_FB_LEAVE_OTHER = 0,    /* 1a：有备份，但装完之后别的系统换上了自己的引导程序：回落路径留着；备份删了不丢就删
                                 * （gk3w_fallback_bak_disposable），是别的系统的原件才留着 */
    GK3W_FB_RESTORE_ORIGINAL,   /* 1b：换回备份（装之前那里是别的系统的引导程序） */
    GK3W_FB_USE_W,              /* 1c：换成当前的 bootmgfw.efi */
    GK3W_FB_USE_BAK,            /* 1c：没有 bootmgfw.efi，用装机那天的 Windows 拷贝 */
    GK3W_FB_NO_WINDOWS,         /* 1c：该换却没有可换的，拒绝 */
    GK3W_FB_UNTOUCHED,          /* 1d：这一套安装没动过回落路径，留着 */
} gk3w_fallback_action;
gk3w_fallback_action gk3w_fallback_decide(const uint8_t *cur, size_t cur_len, const uint8_t *w, size_t w_len,
                                          const uint8_t *bak, size_t bak_len);

/* .before-gaokun3 删了会不会丢东西：它是 systemd-boot 或 Visor（我们早先装的，或没有配置的），或者它是 Windows 启动
 * 管理器而 EFI/Microsoft/Boot/bootmgfw.efi 还在 —— 这几种删了都不丢 */
int gk3w_fallback_bak_disposable(const uint8_t *bak, size_t bak_len, const uint8_t *w, size_t w_len);

/* 卸载（Windows 的 uninstall、Live 删安装器分区时撤回 ESP 的改动）时 EFI/visor/ 怎么办。visor_after：卸载之后
 * 回落路径上是 Visor（有 foreign 时回落路径不动，Visor 就留在那里）；conf_ours：现在的 EFI/visor/boot.conf 在、而且是
 * 我们写的（gk3w_is_our_boot_conf）；bak：EFI/visor/boot.conf.before-gaokun3 在不在（装之前已有、不是我们写的 boot.conf）。
 * 资源指安装器写的 EFI/visor/icons/(*).png 与 logo.png（backgrounds/ 不算：安装器从未发布过写壁纸的版本，那里的文件是
 * 用户自己用 Visor 的 install.sh 装的）。 */
typedef enum {
    GK3W_VISOR_KEEP = 0,        /* 都留着：回落路径上的 Visor 照我们的 boot.conf 运行（删了就按 Visor 的缺省配置：fork 从
                                 * v1.6.4-gaokun3.1 起 selfheal=0、restore_fallback=0，上游 Visor 为 1；图标也缺） */
    GK3W_VISOR_RESTORE_CONF,    /* 回落路径上的 Visor 留着，资源也留着；boot.conf 不是我们的，从 .before-gaokun3 换回 */
    GK3W_VISOR_REMOVE_ASSETS,   /* 只删资源；有 .before-gaokun3 就把 boot.conf 换回（装之前的 boot.conf 是别人的，不能整个删） */
    GK3W_VISOR_REMOVE_ALL,      /* 整个 EFI/visor/ 删掉：boot.conf 是我们的、装之前也没有别的 boot.conf */
} gk3w_visor_action;
gk3w_visor_action gk3w_visor_uninstall_decide(int visor_after, int conf_ours, int bak);

/* 换上 Visor 之前回落路径的原件怎么留。cur = 现在的 EFI/BOOT/BOOTAA64.EFI，w = bootmgfw.efi，bak = 已有的
 * .before-gaokun3，nw = 要写的 Visor，sd = 安装器随带的 systemd-boot（只用来比对），foreign = ESP 上有别的系统的
 * 启动条目或 UKI（同 gk3w_esp_others）；不存在的给 NULL。回落路径上的 systemd-boot 与随带的那一份字节不同、而 ESP 上
 * 有 foreign 时，是用户的发行版用 bootctl install 装的，按别的系统的引导程序处理。 */
typedef enum {
    GK3W_BK_NONE = 0,           /* 不用留：回落路径不存在，或现在的文件覆盖了也不丢（我们装的 systemd-boot / Visor、
                                 * Windows 启动管理器、或就是备份本身） */
    GK3W_BK_SAVE,               /* 还没有备份：把现在的文件留成 .before-gaokun3 */
    GK3W_BK_REPLACE,            /* 已有的备份删了不丢，现在的是别的系统的引导程序：用现在的换掉备份 */
    GK3W_BK_CONFLICT,           /* 现在的是别的系统的引导程序，已有的备份也是：两份都不能丢，拒绝安装 */
} gk3w_backup_action;
gk3w_backup_action gk3w_install_backup_decide(const uint8_t *cur, size_t cur_len, const uint8_t *w, size_t w_len,
                                              const uint8_t *bak, size_t bak_len, const uint8_t *nw, size_t nw_len,
                                              const uint8_t *sd, size_t sd_len, int foreign);

/* ── 空间 ── */

typedef struct {
    uint64_t esp_size_mib;      /* ESP 分区大小 */
    int64_t free_kib;           /* 现在的空闲 */
    int64_t need_kib;           /* 这次要多占的（已扣掉会被覆盖的同名文件，含 256 KiB 的余量） */
    int windows;                /* ESP 上有 Windows 的启动管理器 */
    int reinstall;              /* 重新安装（或只换启动管理器）：我们已经在这个 ESP 上，不查分区大小，空闲下限
                                 * GK3W_ESP_REINSTALL_NEED_MIB */
} gk3w_esp_space;

typedef enum {
    GK3W_ESP_OK = 0,
    GK3W_ESP_TOO_SMALL,         /* esp-too-small：重装 Windows 得到的 100 MiB ESP */
    GK3W_ESP_FULL,              /* esp-full：要写的比空闲的多 */
    GK3W_ESP_OTA_ROOM,          /* esp-ota-room：装完之后下一次 OTA 放不下 */
    GK3W_ESP_WIN_RESERVE,       /* esp-win-reserve：扣掉 GK3W_ESP_OTA_NEED_KIB 后，给 Windows 与固件留的不够 32 MiB */
    GK3W_ESP_FULL_MIN,          /* esp-full：空闲不到下限 */
} gk3w_esp_check;

gk3w_esp_check gk3w_esp_space_check(const gk3w_esp_space *in);
const char *gk3w_esp_check_code(gk3w_esp_check c);

#endif
