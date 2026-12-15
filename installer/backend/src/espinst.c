/* 往 ESP 上装新布局：两个后端共用的步骤与判定（说明见 espinst.h）。 */
#include "espinst.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gk3core.h"

#define FILE_MAX (64u << 20)

static const char FALLBACK[] = "EFI/BOOT/BOOTAA64.EFI";
static const char FALLBACK_BAK[] = "EFI/BOOT/BOOTAA64.EFI.before-gaokun3";
static const char BOOTMGFW[] = "EFI/Microsoft/Boot/bootmgfw.efi";
static const char BOOT_CONF_BAK[] = "EFI/visor/boot.conf.before-gaokun3";
static const char STAGE1[] = "EFI/gk3boot/gk3boot.efi";
static const char LOADER_CONF[] = "loader/loader.conf";

/* ── 小工具 ── */

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int ends_ci(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    if (a < b)
        return 0;
    for (size_t i = 0; i < b; i++)
        if (lower(s[a - b + i]) != lower(suf[i]))
            return 0;
    return 1;
}

static int contains_ci(const char *s, const char *needle)
{
    size_t n = strlen(s), m = strlen(needle);
    for (size_t i = 0; i + m <= n; i++) {
        size_t k = 0;
        while (k < m && lower(s[i + k]) == lower(needle[k]))
            k++;
        if (k == m)
            return 1;
    }
    return 0;
}

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (lower(*a) != lower(*b))
            return 0;
    return *a == *b;
}

static int same_bytes(const uint8_t *a, size_t al, const uint8_t *b, size_t bl)
{
    return a && b && al == bl && !memcmp(a, b, al);
}

static int is_ver_char(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '+' ||
           c == '-';
}

/* 第一级的标记 "gk3boot-stage1 <版本> s1abi=<N>" 里的 N（十进制，最多 9 位，其后不是版本串的字符）：有几处取最大的；
 * 不是 PE 或没有标记返回 0 */
static unsigned stage1_abi(const uint8_t *b, size_t n)
{
    static const char tag[] = "gk3boot-stage1 ", key[] = " s1abi=";
    const size_t tl = sizeof tag - 1, kl = sizeof key - 1;
    unsigned best = 0;
    if (n < 2 || memcmp(b, "MZ", 2))
        return 0;
    for (size_t i = 0; i + tl < n; i++) {
        size_t k = i + tl, digits = 0;
        unsigned v = 0;
        if (b[i] != (uint8_t)tag[0] || memcmp(b + i, tag, tl))
            continue;
        while (k < n && is_ver_char(b[k]))
            k++;
        if (k == i + tl || n - k < kl || memcmp(b + k, key, kl))
            continue;
        for (k += kl; k < n && b[k] >= '0' && b[k] <= '9' && digits < 9; k++, digits++)
            v = v * 10 + (unsigned)(b[k] - '0');
        if (digits && (k == n || !is_ver_char(b[k])) && v > best)
            best = v;
    }
    return best;
}

/* 二进制里有没有 tag，而且紧跟着的不是版本串的字符（"… s1abi=2" 不能认成 "… s1abi=20"） */
static int has_word(const uint8_t *b, size_t n, const char *tag)
{
    size_t tl = strlen(tag);
    for (size_t i = 0; i + tl <= n; i++)
        if (b[i] == (uint8_t)tag[0] && !memcmp(b + i, tag, tl) && (i + tl == n || !is_ver_char(b[i + tl])))
            return 1;
    return 0;
}

/* ESP 上 rel 与 data 逐字节相同（不存在、读不了都算不同） */
static int file_same(const gk3w_efs *fs, const char *rel, const uint8_t *data, size_t len)
{
    uint8_t *b = NULL;
    size_t n = 0;
    int same = fs->read(fs->ctx, rel, &b, &n, len + 1) == 0 && n == len && !memcmp(b, data, len);
    free(b);
    return same;
}

/* 往 ESP 上写这个文件要多占多少 KiB（同名旧文件只算变大的部分，按 4 KiB 簇向上取整） */
static int64_t delta(const gk3w_efs *fs, const char *rel, uint64_t newsz)
{
    int64_t old = fs->size(fs->ctx, rel);
    if (old < 0)
        old = 0;
    return (int64_t)newsz > old ? ((int64_t)newsz - old + 4095) / 4096 * 4 : 0;
}

/* 写 .tmp 再改名的文件：改名之前旧文件与 .tmp 同时占着（旧文件在、内容又不同时）的那一份（KiB） */
static int64_t replaced(const gk3w_efs *fs, const char *rel, const uint8_t *data, size_t len)
{
    int64_t old = fs->size(fs->ctx, rel);
    return old >= 0 && !file_same(fs, rel, data, len) ? old / 1024 + 4 : 0;
}

static int rel_add(char (**v)[GK3W_REL_MAX], size_t *n, size_t *cap, const char *s)
{
    if (strlen(s) >= GK3W_REL_MAX)
        return -1;
    if (*n == *cap) {
        size_t c = *cap ? *cap * 2 : 16;
        char(*nv)[GK3W_REL_MAX] = realloc(*v, c * sizeof **v);
        if (!nv)
            return -1;
        *v = nv;
        *cap = c;
    }
    memcpy((*v)[(*n)++], s, strlen(s) + 1);
    return 0;
}

/* ── 要装的东西 ── */

static int load(const gk3w_efs *d, const char *rel, uint8_t **b, size_t *n, gk3w_touched t, const char *code, const char *human)
{
    int r = d->read(d->ctx, rel, b, n, FILE_MAX);
    if (r == 0 && *n)
        return 0;
    if (r == 0) {
        free(*b);
        *b = NULL;
    }
    return d->fail(d->ctx, t, code, rel, human);
}

typedef struct {
    char (*names)[GK3W_REL_MAX];
    size_t n, cap;
    int bad;
} namelist;

static int png_cb(void *arg, const char *name, int is_dir)
{
    namelist *l = arg;
    if (is_dir || !ends_ci(name, ".png") || name[0] == '.')
        return 0;
    if (rel_add(&l->names, &l->n, &l->cap, name)) {
        l->bad = 1;
        return 1;
    }
    return 0;
}

static int name_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

int gk3w_bootset_visor(gk3w_bootset *b, const gk3w_efs *d, gk3w_touched t)
{
    namelist icons = {0};
    /* 壁纸不装：boot.conf 不写 background=，Visor 不会显示它 */
    static const char *const fixed[] = {"logo.png"};
    const size_t n_fixed = sizeof fixed / sizeof fixed[0];
    if (load(d, "visor_aa64.efi", &b->visor, &b->visor_len, t, "visor-missing", "the Visor boot manager (visor_aa64.efi) is missing or unreadable"))
        return -1;
    if (b->visor_len < 2 || memcmp(b->visor, "MZ", 2) || !gk3w_is_visor(b->visor, b->visor_len))
        return d->fail(d->ctx, t, "visor-missing", "visor_aa64.efi", "visor_aa64.efi is not a Visor build (no PE header or no VISORFT1{ manifest)");
    if (d->list(d->ctx, "icons", png_cb, &icons) < 0 || icons.bad || !icons.n) {
        free(icons.names);
        return d->fail(d->ctx, t, "visor-missing", "icons", "the Visor icons (the .png files in icons/) are missing or unreadable");
    }
    qsort(icons.names, icons.n, sizeof *icons.names, name_cmp);
    b->assets = calloc(icons.n + n_fixed, sizeof *b->assets);
    if (!b->assets) {
        free(icons.names);
        return d->fail(d->ctx, t, "nomem", "icons", "out of memory");
    }
    for (size_t i = 0; i < icons.n + n_fixed; i++) {
        gk3w_efile *f = &b->assets[i];
        uint8_t *data = NULL;
        size_t len = 0;
        if (i < icons.n)
            snprintf(f->rel, sizeof f->rel, "icons/%s", icons.names[i]);
        else
            snprintf(f->rel, sizeof f->rel, "%s", fixed[i - icons.n]);
        if (load(d, f->rel, &data, &len, t, "visor-missing", "a Visor resource file is missing or unreadable")) {
            free(icons.names);
            return -1;
        }
        f->data = data;
        f->len = len;
        b->n_assets = i + 1;
    }
    free(icons.names);
    return 0;
}

int gk3w_bootset_gk3boot(gk3w_bootset *b, const gk3w_efs *d, gk3w_touched t)
{
    uint8_t *v = NULL;
    size_t n = 0;
    char tag[128];
    if (load(d, "version", &v, &n, t, "gk3boot-missing", "the gk3boot version file is missing or unreadable"))
        return -1;
    while (n && (v[n - 1] == '\n' || v[n - 1] == '\r' || v[n - 1] == ' '))
        n--;
    if (n >= sizeof b->ver)
        n = 0;
    memcpy(b->ver, v, n);
    b->ver[n] = 0;
    free(v);
    if (!gk3_s2_ver_ok(b->ver))
        return d->fail(d->ctx, t, "gk3boot-missing", "version", "the gk3boot version is not a usable version string");
    if (load(d, "gk3boot-stage1.efi", &b->s1, &b->s1_len, t, "gk3boot-missing", "the gk3boot first stage (gk3boot-stage1.efi) is missing or unreadable"))
        return -1;
    /* 第一级的 ABI 要是编进来的 libgk3core 的（检查 boot.img 的第二级用的就是它，release.h 的 gk3w_s2_check）：ABI 不同的
     * 第一级不认这里放行的第二级 */
    snprintf(tag, sizeof tag, "gk3boot-stage1 %s s1abi=%u", b->ver, GK3_S1_ABI);
    if (b->s1_len < 2 || memcmp(b->s1, "MZ", 2) || !has_word(b->s1, b->s1_len, tag))
        return d->fail(d->ctx, t, "gk3boot-missing", "gk3boot-stage1.efi",
                       "gk3boot-stage1.efi is not the first stage of this gk3boot version and first-stage ABI (no PE header or marker)");
    return 0;
}

void gk3w_bootset_free(gk3w_bootset *b)
{
    free(b->visor);
    for (size_t i = 0; i < b->n_assets; i++)
        free((uint8_t *)b->assets[i].data);
    free(b->assets);
    free(b->s1);
    free(b->sd);
    memset(b, 0, sizeof *b);
}

/* ── ESP 上有没有 Android ── */

static int android_cb(void *arg, const char *name, int is_dir)
{
    if (is_dir)
        return 0;
    if (ieq(name, "gk3-android.conf") || (ends_ci(name, ".conf") && contains_ci(name, "-android-"))) {
        *(int *)arg = 1;
        return 1;
    }
    return 0;
}

int gk3w_esp_android(const gk3w_efs *fs)
{
    int a = 0, k;
    if (fs->list(fs->ctx, "loader/entries", android_cb, &a) < 0)
        return -1;
    if (a)
        return 1;
    k = fs->kind(fs->ctx, STAGE1);
    return k < 0 ? -1 : k == 1;
}

int gk3w_esp_fallback_state(const gk3w_efs *fs)
{
    uint8_t *cur = NULL, *w = NULL;
    size_t cl = 0, wl = 0;
    int r, st;
    if ((r = fs->read(fs->ctx, FALLBACK, &cur, &cl, FILE_MAX)) < 0)
        return -1;
    if (r == 1 || !cl) {
        free(cur);
        return GK3W_FBS_MISSING;
    }
    if (gk3w_is_visor(cur, cl) || gk3w_is_systemd_boot(cur, cl)) {
        st = GK3W_FBS_OURS;
    } else if (gk3w_is_windows_boot_manager(cur, cl)) {
        st = GK3W_FBS_WINDOWS;
    } else if ((r = fs->read(fs->ctx, BOOTMGFW, &w, &wl, FILE_MAX)) < 0) {
        st = -1;
    } else {
        st = r == 0 && same_bytes(cur, cl, w, wl) ? GK3W_FBS_WINDOWS : GK3W_FBS_OTHER;
    }
    free(cur);
    free(w);
    return st;
}

/* ── 扫描 ── */

typedef struct {
    gk3w_ei *e;
    namelist keep;              /* 留下的 .conf：它们引用的旧版本目录与 <machine-id>/ 下的目录不删 */
    namelist check;             /* 要看正文才能定删不删的条目（gk3w_entry_cleanup 返回 GK3W_ENT_READ）：列完之后再读 */
    namelist vers;              /* EFI/gk3boot/ 下以前的版本目录（old_ver_dir） */
    namelist mids;              /* ESP 根目录下 32 位十六进制的目录（旧布局的 <machine-id>/） */
    namelist ukis;              /* EFI/Linux/ 下 Visor 收的文件在它里面的样子（visor_view：截到 127 个码元之后以 .efi 结尾的） */
    namelist sd_ukis;           /* EFI/Linux/ 下 systemd-boot 列出的 *.efi 中文件名只有可打印 ASCII 的，原样（sd_names_nothing） */
    unsigned uki;
    int old_android;            /* 有清理要删的旧布局 Android 条目（<mid>-android-*、gk3boot-android-*、gk3prev-android-*） */
    int unlisted;               /* loader/entries 里有名字太长、记不进 keep 的 .conf：看不出它引用了哪个目录 */
    int bad;
} scan_ctx;

/* loader/entries 里的 rel 记进要删的清单 */
static void mark_delete(scan_ctx *s, const char *rel)
{
    if (rel_add(&s->e->del, &s->e->n_del, &s->e->cap_del, rel))
        s->bad = 1;
    /* .conf.staged 半成品与 .conf.disabled 不算（外层不读它们）：bootmgr 据此认出过时的 boot.conf（gk3w_ei_scan） */
    if (ends_ci(rel, ".conf") && contains_ci(rel, "-android-"))
        s->old_android = 1;
}

static int entries_cb(void *arg, const char *name, int is_dir)
{
    scan_ctx *s = arg;
    gk3w_ei *e = s->e;
    char rel[GK3W_REL_MAX];
    if (is_dir)
        return 0;
    if ((size_t)snprintf(rel, sizeof rel, "loader/entries/%s", name) >= sizeof rel) {
        /* "loader/entries/<名字>" 放不进 GK3W_REL_MAX（名字 241 字节起；Windows 后端列出的是 UTF-8，约 79 个汉字加 .conf
         * 就到了）：我们写的条目没有这么长的，清理不动它。.conf 照样算别的系统的条目（名字 256 字节起 gk3w_our_entry_name
         * 一律认作不是我们的）；它没有记进 keep，看不出引用了哪个目录，旧版本目录与 <machine-id>/ 下的目录都留着 */
        if (ends_ci(name, ".conf")) {
            if (!gk3w_our_entry_name(name))
                e->foreign++;
            s->unlisted = 1;
        }
        return 0;
    }
    if (gk3w_foreign_entry_name(name))
        e->foreign++;
    if (e->mode != GK3W_EI_MEDIA && !e->fresh) {
        gk3w_entry_action a = gk3w_entry_cleanup(name, NULL, 0);
        if (a == GK3W_ENT_READ) {
            if (rel_add(&s->check.names, &s->check.n, &s->check.cap, rel))
                s->bad = 1;
            return s->bad;
        }
        if (a == GK3W_ENT_DELETE) {
            mark_delete(s, rel);
            return s->bad;
        }
    }
    if (ends_ci(name, ".conf") && rel_add(&s->keep.names, &s->keep.n, &s->keep.cap, rel))
        s->bad = 1;
    return s->bad;
}

/* 要看正文的条目（直连、救援与 recovery 条目的名字）：读出来按 gk3w_entry_cleanup 定。读不了（I/O 错误、大于 1 MiB）就留着，
 * 同 HAL；留下的条目读不了时，它可能引用的目录也都留着（kept_entry_refs） */
static void check_entries(scan_ctx *s, const gk3w_efs *fs)
{
    static const size_t pl = sizeof "loader/entries/" - 1;
    for (size_t i = 0; i < s->check.n && !s->bad; i++) {
        const char *rel = s->check.names[i];
        uint8_t *c = NULL;
        size_t cl = 0;
        gk3w_entry_action a = GK3W_ENT_KEEP;
        if (fs->read(fs->ctx, rel, &c, &cl, 1u << 20))
            fs->log("ESP: cannot read %s, so it cannot be told whether it is an old boot entry: kept", rel);
        else
            a = gk3w_entry_cleanup(rel + pl, c, cl);
        free(c);
        if (a == GK3W_ENT_DELETE)
            mark_delete(s, rel);
        else if (rel_add(&s->keep.names, &s->keep.n, &s->keep.cap, rel))
            s->bad = 1;
    }
}

/* v 只有可打印的 ASCII，不带 '?'（FAT 上的文件名不能带它；Live 列出文件名时把 Latin-1 以外的字符记成 '?'，见 visor_view） */
static int plain_ascii(const char *v)
{
    for (; *v; v++)
        if ((uint8_t)*v < 0x20 || (uint8_t)*v > 0x7e || *v == '?')
            return 0;
    return 1;
}

/* EFI/Linux 下的文件名 name 在 Visor 里的样子，写进 out（129 字节）；截过之后仍以 .efi 结尾时返回 1（其中 Visor 当作
 * 引导程序跳过的另由 visor_skips_uki 判定）。
 *   - Visor 用 CHAR16 name[128] 读目录项，只拷前 127 个 UTF-16 码元（src/config/config_discover.c 的 scan_uki_dir、
 *     src/core/efi_file.c 的 read_dirent_core），截过之后仍以 .efi 结尾的才收，条目名是它去掉最后 4 个字符（同在 scan_uki_dir）。
 *   - 两个后端列出的名字编码不同：Windows 是 UTF-8（win/espw.c 经 gk3w_w2u），Live 是 vfat 按内核默认的 iocharset 列出的
 *     单字节（挂载不带选项，linux/files.c；ROM 内核为 iso8859-1，未开 FAT_DEFAULT_UTF8），Latin-1 以外的字符列成 '?'。这里
 *     把 ASCII 以外的每个 UTF-16 码元都记成一个 '?'：合 UTF-8 的多字节序列按它的码元数（四字节的是代理对，两个），其余
 *     高位字节各一个。Visor 的 id_from_name 同样把这些码元当作字母、数字以外的字符，所以由此换出的 ID（visor_name_id）
 *     两个后端相同。码元数在 Windows 上是准的；Live 上几个 Latin-1 字符恰好拼成合法的 UTF-8 序列时（例如 Ã©，字节
 *     C3 A9）会少算，只在名字长到 127 个码元上下时影响收不收、截在哪里。
 *   - 截过的名字前面另加一个 '?'：ID 不变，只参与查重名。它在盘上不叫这个名字，Visor 照它拼出的路径也找不到文件。
 * 带 '?' 的都不会被当作原来的默认项所指的文件（uki_visor_id 不换带 '?' 的值）。ASCII 的名字原样拷贝 */
static int visor_view(const char *name, char out[129])
{
    const uint8_t *s = (const uint8_t *)name;
    size_t k = 1;   /* out[1..128) 放 Visor 读到的码元，out[0] 留给截过时加的 '?' */
    int cut = 0;
    while (*s) {
        size_t len = 1, units = 1;
        if (*s >= 0xC2 && *s <= 0xF4) {
            len = *s <= 0xDF ? 2 : *s <= 0xEF ? 3 : 4;
            units = len == 4 ? 2 : 1;
            for (size_t i = 1; i < len; i++)
                if ((s[i] & 0xC0) != 0x80) {
                    len = units = 1;
                    break;
                }
        }
        if (k + units > 128) {
            /* 放不下：Visor 拷到第 127 个码元为止，跨在边界上的代理对只留前一半 */
            if (k < 128)
                out[k++] = '?';
            cut = 1;
            break;
        }
        if (*s < 0x80)
            out[k++] = (char)*s;
        else
            while (units--)
                out[k++] = '?';
        s += len;
    }
    out[k] = 0;
    if (cut)
        out[0] = '?';
    else
        memmove(out, out + 1, k);
    return ends_ci(out, ".efi");
}

static int uki_cb(void *arg, const char *name, int is_dir)
{
    scan_ctx *s = arg;
    char view[129];
    if (is_dir)
        return 0;
    if (ends_ci(name, ".efi")) {
        s->uki++;
        /* systemd-boot 列出的 UKI（sd:2378-2414：不以 . 开头，以 .efi 结尾；以 auto- 开头的它也不列，但这样的值
         * sd_names_nothing 在前面已按 auto-* 处理）。文件名带 ASCII 以外字符的不记：换算得出名字的值只有 ASCII
         * （gk3w_default_from_sd），systemd-boot 的 ID 只把 A-Z 换成小写，它们对不上；只有 ASCII 的名字最长 255 字节 */
        if (name[0] != '.' && plain_ascii(name) && rel_add(&s->sd_ukis.names, &s->sd_ukis.n, &s->sd_ukis.cap, name))
            s->bad = 1;
    }
    /* bootmgr 换算 UKI 的默认项与比对 ID 用（uki_visor_id、uki_with_visor_id）：记 Visor 收的文件在它里面的样子。Visor 先截
     * 到 127 个码元，再看是不是以 .efi 结尾，所以每个文件都要看：截过之后不以 .efi 结尾的不收、不记；整个文件名不以 .efi
     * 结尾、截过之后才以 .efi 结尾的（例如 <113 个 _>arch-linux.efi.bak）它照收 */
    if (visor_view(name, view) && rel_add(&s->ukis.names, &s->ukis.n, &s->ukis.cap, view))
        s->bad = 1;
    return s->bad;
}

/* 清理旧布局时，删掉我们的条目之后留下的条目（用户自己的、测试工具写的）有没有引用 path（以前的版本目录
 * "/EFI/gk3boot/<版本>/"、"/<machine-id>/android/" 这样的目录；what 是日志里的写法）。看不出某个条目引用了什么时
 * 宁可当作引用了（多占一点 ESP，之后看得出时再删），不能删掉用户条目还在用的：
 *   - 条目的名字太长，没有记下来（unlisted）；
 *   - 条目读不了（大于 1 MiB、I/O 错误）；
 *   - 列出的名字带 '?'：FAT 上的文件名不能带它，这是 Live 上 vfat 按挂载的 iocharset（不带选项，ROM 内核为
 *     iso8859-1）表示不了的字符。vfat 按名字查找时把盘上的长文件名同样换算之后再比（fs/fat/dir.c 的
 *     fat_search_long），按这个名字打开的是第一个换算之后同名的条目：只差在这些字符上的两个条目（中x.conf 与
 *     文x.conf 都列成 ?x.conf）读到的都是前一个，后一个引用的目录就会被删掉。Windows 后端列出的是 UTF-8，
 *     没有这样的名字 */
static int kept_entry_refs(const scan_ctx *s, const gk3w_efs *fs, const char *path, const char *what)
{
    if (s->unlisted) {
        fs->log("ESP: loader/entries has an entry whose name is too long to check, which may use %s/: the directory is kept", what);
        return 1;
    }
    for (size_t j = 0; j < s->keep.n; j++) {
        uint8_t *c = NULL;
        size_t cl = 0;
        int used = 0;
        if (strchr(s->keep.names[j], '?')) {
            used = 1;
            fs->log("ESP: cannot tell which entry %s is (listed with '?': characters this mount cannot show), which may use %s/: the directory is kept",
                    s->keep.names[j], what);
        } else if (fs->read(fs->ctx, s->keep.names[j], &c, &cl, 1u << 20)) {
            used = 1;
            fs->log("ESP: cannot read %s, which may use %s/: the directory is kept", s->keep.names[j], what);
        } else if ((used = gk3w_entry_refs_path(c, cl, path)) < 0) {
            fs->log("ESP: out of memory while checking %s, which may use %s/: the directory is kept", s->keep.names[j], what);
        } else if (used) {
            fs->log("ESP: %s/ is used by %s, kept", what, s->keep.names[j]);
        }
        free(c);
        if (used)
            return 1;
    }
    return 0;
}

static int mids_cb(void *arg, const char *name, int is_dir)
{
    scan_ctx *s = arg;
    if (is_dir && gk3w_is_machine_id(name) && rel_add(&s->mids.names, &s->mids.n, &s->mids.cap, name))
        s->bad = 1;
    return s->bad;
}

/* <machine-id>/ 里 android/ 与 rescue/ 这两个目录以外的项数（同名的文件也算别的东西） */
static int mid_others_cb(void *arg, const char *name, int is_dir)
{
    if (!is_dir || (!ieq(name, "android") && !ieq(name, "rescue")))
        ++*(int *)arg;
    return 0;
}

/* EFI/gk3boot/ 下以前的版本目录（ROM v1.0.0 的 EFI/gk3boot/<版本>/）：名字合版本串的规则（gk3_s2_ver_ok），不是那里的
 * 保留名 gk3boot.efi、log、probe（不分大小写），也不以 .new 结尾（写文件时的临时名）。gk3boot.efi 是第一级，log/ 是
 * 第二级的日志，probe/ 是 gk3probe 的目录 */
static int old_ver_dir(const char *name)
{
    static const char *const reserved[] = {"gk3boot.efi", "log", "probe"};
    if (!gk3_s2_ver_ok(name) || ends_ci(name, ".new"))
        return 0;
    for (size_t i = 0; i < sizeof reserved / sizeof reserved[0]; i++)
        if (ieq(name, reserved[i]))
            return 0;
    return 1;
}

static int vers_cb(void *arg, const char *name, int is_dir)
{
    scan_ctx *s = arg;
    if (is_dir && old_ver_dir(name) && rel_add(&s->vers.names, &s->vers.n, &s->vers.cap, name))
        s->bad = 1;
    return s->bad;
}

/* 清理之后还在的条目（keep：loader/entries/<名字>.conf）里有没有别的系统的 BLS 条目 <stem>.conf（ASCII 不分大小写，FAT
 * 上的名字就是这样比的）：有就把它在盘上的名字（去掉 .conf，Visor 下的条目 ID）拷进 out */
static int foreign_bls(const namelist *keep, const char *stem, char *out)
{
    static const char pfx[] = "loader/entries/";
    const size_t pl = sizeof pfx - 1, sl = strlen(stem);
    for (size_t i = 0; i < keep->n; i++) {
        const char *name = keep->names[i] + pl;
        size_t nl;
        if (strncmp(keep->names[i], pfx, pl) || !gk3w_foreign_entry_name(name))
            continue;
        nl = strlen(name);
        if (nl != sl + 5 || !ends_ci(name, ".conf"))
            continue;
        {
            size_t k = 0;
            while (k < sl && lower(name[k]) == lower(stem[k]))
                k++;
            if (k < sl)
                continue;
        }
        memcpy(out, name, sl);
        out[sl] = 0;
        return gk3w_boot_conf_id_ok(out);
    }
    return 0;
}

/* systemd-boot 的启动计数（sd:1311-1377）：name[0..nl) 是去掉 .conf、.efi 之后的文件名，结尾是 +N 或 +N-M（最后一个 +，
 * 后面是数字，可再接 - 与数字，然后就是后缀）时返回去掉它之后的长度，否则返回 nl。systemd-boot 的条目 ID 不带计数 */
static size_t sd_uncounted(const char *name, size_t nl)
{
    const char *plus = NULL, *q;
    for (size_t k = 0; k < nl; k++)
        if (name[k] == '+')
            plus = name + k;
    if (!plus || plus[1] < '0' || plus[1] > '9')
        return nl;
    for (q = plus + 1; *q >= '0' && *q <= '9'; q++)
        ;
    if (*q == '-' && q[1] >= '0' && q[1] <= '9')
        for (q++; *q >= '0' && *q <= '9'; q++)
            ;
    return q == name + nl ? (size_t)(plus - name) : nl;
}

/* EFI/Linux 下有没有 systemd-boot 列出的 UKI（sd_ukis），文件名去掉启动计数之后是 f[0..fl)（以 .efi 结尾；ASCII 不分
 * 大小写）。文件在就算，不核对它是不是 systemd-boot 认得的 UKI */
static int sd_uki_named(const namelist *sd_ukis, const char *f, size_t fl)
{
    for (size_t i = 0; i < sd_ukis->n; i++) {
        const char *name = sd_ukis->names[i];
        size_t nl = sd_uncounted(name, strlen(name) - 4), k;
        if (nl + 4 != fl)
            continue;
        for (k = 0; k < nl && lower(name[k]) == lower(f[k]); k++)
            ;
        if (k == nl)
            return 1;
    }
    return 0;
}

/* systemd-boot 下 LoaderEntryDefault 的值 v 匹配不到任何条目（调用方已知它换算得出名字，因而只含 ID 允许的字符，而清理
 * 之后 loader/entries 里没有这个条目）。ASCII 不分大小写，名字都去掉启动计数 +N[-M] 再比：
 *   - v 是 <名字>.conf：盘上没有同名的条目；v 是 <名字>：systemd-boot 本来就没有这样的 ID（BLS 条目的 ID 都带 .conf）；
 *   - v 以 .efi 结尾或含 .efi@：EFI/Linux 下 systemd-boot 列出的 UKI 里没有它所指的文件。UKI 的 ID 是小写的文件名，
 *     第二个起的 profile 的 ID 是 <文件名>@<profile 的 ID 或序号>（sd:2319-2343），所以文件名是整个值（以 .efi 结尾时），
 *     或某个 .efi@ 之前、到 .efi 为止的部分（profile 的 ID 里也可能有 .efi@，每一处都看）。文件在、而 systemd-boot 没有
 *     这个 profile，或文件不是它认得的 UKI 时，同样看不出，不算。
 * auto-*（自动条目）与 @saved 在 ESP 上看不出有没有匹配，不算 */
static int sd_names_nothing(const namelist *keep, const namelist *sd_ukis, const char *v)
{
    static const char pfx[] = "loader/entries/";
    const size_t pl = sizeof pfx - 1;
    size_t vl = strlen(v);
    if ((vl > 5 && lower(v[0]) == 'a' && lower(v[1]) == 'u' && lower(v[2]) == 't' && lower(v[3]) == 'o' && v[4] == '-') ||
        v[0] == '@')
        return 0;
    if (ends_ci(v, ".efi") || contains_ci(v, ".efi@")) {
        if (ends_ci(v, ".efi") && sd_uki_named(sd_ukis, v, vl))
            return 0;
        for (size_t k = 0; k + 5 <= vl; k++)
            if (v[k] == '.' && lower(v[k + 1]) == 'e' && lower(v[k + 2]) == 'f' && lower(v[k + 3]) == 'i' && v[k + 4] == '@' &&
                sd_uki_named(sd_ukis, v, k + 4))
                return 0;
        return 1;
    }
    if (!ends_ci(v, ".conf"))
        return 1;
    vl -= 5;
    for (size_t i = 0; i < keep->n; i++) {
        const char *name = keep->names[i] + pl;
        size_t nl, k;
        if (strncmp(keep->names[i], pfx, pl) || !ends_ci(name, ".conf"))
            continue;
        nl = sd_uncounted(name, strlen(name) - 5);
        if (nl != vl)
            continue;
        for (k = 0; k < vl && lower(name[k]) == lower(v[k]); k++)
            ;
        if (k == vl)
            return 0;
    }
    return 1;
}

/* Visor 的 id_from_name（Visor 的 src/boot/loader_iface.c）：name[0..n) 里的大写换成小写，字母、数字以外的连续
 * 字符换成一个 -，去掉两头的 -，拷进 out（max + 1 字节）。name 是 visor_view 记下的样子，ASCII 以外的码元已记成 '?'，
 * 同样并进一个 -。结果为空（Visor 这时用 visor-entry-<序号>）或长于 max 时返回 0。Visor 自己不限 ID 的长度：换出写进
 * boot.conf 的 default= 时 max 取 GK3W_ID_MAX；只比对 ID 时（uki_with_visor_id）取 128，visor_view 记下的名字
 * 没有更长的，等于不限 */
static int visor_name_id(const char *name, size_t n, char *out, size_t max)
{
    char t[128];
    size_t k = 0;
    if (n >= sizeof t)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = lower(name[i]);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            t[k++] = c;
        else if (k > 0 && t[k - 1] != '-')
            t[k++] = '-';
    }
    while (k > 0 && t[k - 1] == '-')
        k--;
    if (!k || k > max)
        return 0;
    memcpy(out, t, k);
    out[k] = 0;
    return 1;
}

/* Visor 自动找条目时当作引导程序、不收进 EFI/Linux 的 .efi（Visor 的 src/config/config_discover.c 的 is_loader_efi，
 * 按整个文件名不分大小写找这些词） */
static int visor_skips_uki(const char *file)
{
    static const char *const skip[] = {"grub", "refind", "shim", "systemd-boot", "bootx64", "bootia32", "bootriscv64",
                                       "mmx64", "fbx64", "mmriscv64", "fbriscv64", "mokmanager", "bootmgr"};
    for (size_t i = 0; i < sizeof skip / sizeof skip[0]; i++)
        if (contains_ci(file, skip[i]))
            return 1;
    return 0;
}

/* EFI/Linux 下除 except 之外有没有 Visor 收的 UKI（ukis 是 visor_view 记下的样子，Visor 当作引导程序跳过的不算）在 Visor 下的
 * ID 是 id。Visor 的条目名是文件名去掉最后 4 个字符（.efi），只有 4 个字符的不去（config_discover.c 的 scan_uki_dir） */
static int uki_with_visor_id(const namelist *ukis, const char *id, const char *except)
{
    char other[129];
    for (size_t i = 0; i < ukis->n; i++) {
        size_t n = strlen(ukis->names[i]);
        if (ukis->names[i] != except && !visor_skips_uki(ukis->names[i]) &&
            visor_name_id(ukis->names[i], n > 4 ? n - 4 : n, other, sizeof other - 1) && !strcmp(other, id))
            return 1;
    }
    return 0;
}

/* loader/entries 里清理之后还在的条目中，有没有 Visor 下 ID 是 v 的 BLS 条目：Visor 下 BLS 条目的 ID 是盘上的文件名去掉
 * .conf（.conf 不分大小写，前面逐字比较，Visor 的 src/boot/loader_iface.c 的 id_from_bls_path 与 entry_by_id），不限长度与字符。只看只有
 * 可打印 ASCII 的 v（plain_ascii），两个后端列出的这种名字相同；Visor 读 loader/entries 的目录项只拷前 159 个码元
 * （src/config/config_bls.c 的 bls_scan），名字更长的条目它读不到 */
static int bls_with_visor_id(const namelist *keep, const char *v)
{
    static const char pfx[] = "loader/entries/";
    const size_t pl = sizeof pfx - 1, vl = strlen(v);
    if (!plain_ascii(v) || vl + 5 > 159)
        return 0;
    for (size_t i = 0; i < keep->n; i++) {
        const char *name = keep->names[i] + pl;
        if (!strncmp(keep->names[i], pfx, pl) && strlen(name) == vl + 5 && ends_ci(name, ".conf") && !strncmp(name, v, vl))
            return 1;
    }
    return 0;
}

/* LoaderEntryDefault 的值 v 是 Visor 永远匹配不到的写法。Visor 按条目 ID 逐字比较（src/boot/loader_iface.c 的
 * entry_by_id）：BLS 条目的 ID 是文件名去掉 .conf，别的条目的 ID 经 id_from_name 只含小写字母、数字与 -，取不到时是
 * visor-entry-<序号>（loader_entry_id；EFI/Linux 下的 UKI 先去掉 .efi 再取名，config_discover.c 的 scan_uki_dir）。所以带通配符 * 或 ? 的
 * （FAT 上的文件名不能带）永远匹配不到；systemd-boot 的其余写法 —— 以 .conf 结尾、@ 开头（@saved）、以 .efi 结尾或含
 * .efi@（UKI 与它的 profile）、auto-*（自动条目）—— 只有 loader/entries 里恰好有 <v>.conf 时（它在 Visor 下的 ID 就是
 * v）才匹配得到。auto-* 还可能恰好是 EFI/Linux 下一个 UKI 在 Visor 下的 ID（文件名以 auto 加字母、数字以外的字符开头，例如
 * auto-linux.efi、Auto Linux.efi：systemd-boot 不列出以 auto- 开头的 UKI，Visor 照收），这时也匹配得到。其余的都是
 * systemd-boot 时代留下的，Visor 只会记一行 WARN 后忽略 */
static int visor_never_matches(const namelist *keep, const namelist *ukis, const char *v)
{
    size_t n = strlen(v);
    int is_auto = n > 5 && lower(v[0]) == 'a' && lower(v[1]) == 'u' && lower(v[2]) == 't' && lower(v[3]) == 'o' && v[4] == '-';
    if (strpbrk(v, "*?"))
        return 1;
    if (!(ends_ci(v, ".conf") || v[0] == '@' || ends_ci(v, ".efi") || contains_ci(v, ".efi@") || is_auto))
        return 0;
    if (bls_with_visor_id(keep, v))
        return 0;
    return !(is_auto && uki_with_visor_id(ukis, v, NULL));
}

/* systemd-boot 下原来的默认项 v 是 EFI/Linux 下的 UKI。systemd-boot 里 UKI 的条目 ID 是小写的文件名，带
 * profile 的是 <文件名>@<profile>（sd:2319-2343）；Visor 把这个文件当作名为"文件名去掉 .efi"的条目，ID 由 id_from_name
 * 得出（Visor 的 src/config/config_discover.c 的 scan_uki_dir、src/boot/loader_iface.c 的 id_from_name 与 loader_entry_id）。以下都成立时把这个 ID 拷进 out
 * （GK3W_ID_MAX + 1 字节）、盘上的文件名拷进 file（GK3W_REL_MAX 字节），返回 1：
 *   - v 以 .efi 结尾，只有可打印的 ASCII、不带 '?'（plain_ascii）。带 profile 的不换：Visor 没有 profile，systemd-boot
 *     列出这个 UKI 时 prev_default 把它当作换不出的、得 Android，不列出时值匹配不到任何条目，改用 loader.conf，见
 *     sd_names_nothing。带 ASCII 以外字符的不换：两个后端读出的变量都是 UTF-8，但列出的文件名编码不同（visor_view），
 *     换不换会随后端而变；
 *   - EFI/Linux 里有这个文件、Visor 收它（比的是 visor_view 记下的样子，ASCII 不分大小写，FAT 上的名字就是这样比的；
 *     带启动计数 +N[-M] 的文件名对不上，不换）；
 *   - 文件名不带 Visor 当作引导程序跳过的词（visor_skips_uki）；换出的 ID 合 gk3w_boot_conf_id_ok；
 *   - Visor 的条目里没有别的条目是同一个 ID：Visor 按顺序取第一个 ID 相同的条目（loader_iface.c 的 entry_by_id），重名时选中的
 *     未必是这个 UKI。比的是清理之后的 BLS 条目（ID 是去掉 .conf 的文件名，区分大小写）、gk3-android、
 *     windows-boot-manager 与 EFI/Linux 里别的 UKI。 */
static int uki_visor_id(const namelist *ukis, const namelist *keep, const char *v, char *out, char *file)
{
    static const char pfx[] = "loader/entries/";
    const size_t pl = sizeof pfx - 1;
    const char *f = NULL;
    char id[GK3W_ID_MAX + 1];
    size_t il;
    if (!ends_ci(v, ".efi") || !plain_ascii(v))
        return 0;
    for (size_t i = 0; i < ukis->n && !f; i++)
        if (ieq(ukis->names[i], v))
            f = ukis->names[i];
    if (!f || visor_skips_uki(f) || !visor_name_id(f, strlen(f) - 4, id, GK3W_ID_MAX) || !gk3w_boot_conf_id_ok(id) ||
        !strcmp(id, GK3W_ID_ANDROID) || !strcmp(id, GK3W_ID_WINDOWS))
        return 0;
    if (uki_with_visor_id(ukis, id, f))
        return 0;
    il = strlen(id);
    for (size_t i = 0; i < keep->n; i++) {
        const char *name = keep->names[i] + pl;
        if (!strncmp(keep->names[i], pfx, pl) && strlen(name) == il + 5 && ends_ci(name, ".conf") && !strncmp(name, id, il))
            return 0;
    }
    snprintf(out, GK3W_ID_MAX + 1, "%s", id);
    snprintf(file, GK3W_REL_MAX, "%s", f);
    return 1;
}

/* systemd-boot 下原来的默认项 v（from 是出处，记日志用）在 Visor 下是哪个条目，写进 id（GK3W_ID_MAX + 1
 * 字节），返回 1；换不了的是 Android。is_var：v 是 LoaderEntryDefault，它匹配不到任何条目时（sd_names_nothing）
 * systemd-boot 接着用 loader.conf 的 default（sd:1797-1808），这里返回 0，由调用方接着读 loader.conf */
static int prev_default(const gk3w_efs *fs, const namelist *keep, const namelist *ukis, const namelist *sd_ukis, const char *v,
                        const char *from, int is_var, char *id)
{
    char file[GK3W_REL_MAX];
    int k;
    if (uki_visor_id(ukis, keep, v, id, file)) {
        fs->log("ESP: the previous default '%s' (%s) is the unified kernel image EFI/Linux/%s, the entry '%s' under Visor", v, from,
                file, id);
        return 1;
    }
    k = gk3w_default_from_sd(v, id);
    if (k == 2 && !foreign_bls(keep, id, id)) {
        if (is_var && sd_names_nothing(keep, sd_ukis, v)) {
            fs->log("ESP: the previous default '%s' (%s) names no boot entry, so systemd-boot went by loader/loader.conf", v, from);
            return 0;
        }
        k = 0;
    }
    if (k) {
        fs->log("ESP: the previous default '%s' (%s) is the entry '%s' under Visor", v, from, id);
    } else {
        fs->log("ESP: the previous default '%s' (%s) has no counterpart under Visor; Android is the default", v, from);
        snprintf(id, GK3W_ID_MAX + 1, "%s", GK3W_ID_ANDROID);
    }
    return 1;
}

/* bootmgr 写的 boot.conf 沿用原来的默认项，不论它是哪个条目，不只 Windows 与 Android。
 *   a. 回落路径上不是 systemd-boot（是 Visor；Windows 修复引导把它换回了 Windows 启动管理器；不在了；别的引导程序），
 *      而 EFI/visor/boot.conf（我们的或用户自己的，写完了的）里有能用的 default=（bc_id）：那是 Visor 的 ID，沿用。
 *      LoaderEntryDefault 是 Visor 的 ID 时不动，照旧优先于 boot.conf；是 Visor 永远匹配不到的写法时（visor_never_matches）
 *      Visor 只会忽略它，写完 ESP 之后删掉（drop_var_default），设置里也就不会显示一个不在列表里的默认项。
 *   b. 否则：读得到 LoaderEntryDefault 就用它，否则用 loader/loader.conf 的 default，按 gk3w_default_from_sd 换成 Visor
 *      的 ID（别的系统的 BLS 条目要在清理之后还在；EFI/Linux 下的 UKI 按 uki_visor_id）；换不了就是 Android。LoaderEntryDefault 匹配不到任何条目（所指的条目
 *      已删除）时同 systemd-boot，接着用 loader.conf 的 default（prev_default）。LoaderEntryDefault 的意思写进了 boot.conf，
 *      写完 ESP 之后删掉它。boot.conf 里有 default= 而没有在用时也走这一条（bc_unused，由 gk3w_ei_scan 判定）：
 *      BC_SD_LIVE，回落路径上正在用 systemd-boot，Visor 并没有在读它，那是以前装新布局时留下的（例如之后降级、用旧
 *      安装器重装，或 bootmgr 在换上 Visor 之前中断）；BC_STALE，回落路径上既不是 systemd-boot 也不是 Visor，而我们写的
 *      boot.conf 与旧布局的 Android 条目并存：写它之后旧安装器又重装过，之后的默认项是在 systemd-boot 下设的。开机得到的
 *      默认项都来自 LoaderEntryDefault 或 loader.conf。
 *   c. 结果是 Windows 启动管理器而 EFI/Microsoft/Boot/bootmgfw.efi 不在：Android。
 * 菜单（autoboot=0）：有其他系统时显示；默认项不是 Android 时也显示（那就有另一个系统，用户要看得到 Android） */
enum { BC_IN_USE = 0, BC_SD_LIVE, BC_STALE };
static void bootmgr_default(gk3w_ei *e, const gk3w_efs *fs, const namelist *keep, const namelist *ukis, const namelist *sd_ukis,
                            const char *bc_id, int bc_partial, int bc_unused, int others)
{
    char v[256] = "", id[GK3W_ID_MAX + 1] = "";
    int found = 0;
    if (bc_id) {
        snprintf(id, sizeof id, "%s", bc_id);
        fs->log("ESP: default entry '%s' kept from EFI/visor/boot.conf", id);
        if (e->var_default_known && e->var_default[0] && visor_never_matches(keep, ukis, e->var_default)) {
            e->drop_var_default = 1;
            fs->log("ESP: LoaderEntryDefault '%s' names no entry under Visor (Visor ignores it): it is deleted after the install", e->var_default);
        }
    } else {
        if (bc_partial)
            fs->log("ESP: EFI/visor/boot.conf was not written to the end; its default= is not used");
        if (bc_unused == BC_SD_LIVE)
            fs->log("ESP: systemd-boot is the boot manager on EFI/BOOT/BOOTAA64.EFI, so EFI/visor/boot.conf is not in use; its default= is not used");
        else if (bc_unused == BC_STALE)
            fs->log("ESP: EFI/visor/boot.conf is ours, but the old layout's Android entries came back after it was written (an older installer has run since): it is out of date and its default= is not used");
        if (e->var_default_known && e->var_default[0]) {
            /* 匹配不到任何条目时同样删掉：systemd-boot 本来就没用它 */
            e->drop_var_default = 1;
            found = prev_default(fs, keep, ukis, sd_ukis, e->var_default, "LoaderEntryDefault", 1, id);
        } else if (!e->var_default_known) {
            fs->log("ESP: EFI variables are not readable here; LoaderEntryDefault is not considered");
        }
        if (!found) {
            uint8_t *lc = NULL;
            size_t ll = 0;
            int r = fs->read(fs->ctx, "loader/loader.conf", &lc, &ll, 1u << 20);
            if (r < 0)
                fs->log("ESP: cannot read loader/loader.conf; its default is not used");
            else if (r == 0 && gk3w_loader_conf_default(lc, ll, v, sizeof v))
                found = prev_default(fs, keep, ukis, sd_ukis, v, "loader/loader.conf", 0, id);
            free(lc);
        }
        if (!found) {
            fs->log("ESP: no previous default entry; Android is the default");
            snprintf(id, sizeof id, "%s", GK3W_ID_ANDROID);
        }
    }
    if (!strcmp(id, GK3W_ID_WINDOWS) && !e->windows) {
        fs->log("ESP: the previous default is the Windows boot manager, but EFI/Microsoft/Boot/bootmgfw.efi is gone; Android is the default");
        snprintf(id, sizeof id, "%s", GK3W_ID_ANDROID);
    }
    snprintf(e->default_id, sizeof e->default_id, "%s", id);
    if (gk3w_boot_conf_make(e->boot_conf_buf, sizeof e->boot_conf_buf, !(others || strcmp(id, GK3W_ID_ANDROID)), id) < 0) {
        /* id 都已按 gk3w_boot_conf_id_ok 核对过，走不到这里 */
        snprintf(e->default_id, sizeof e->default_id, "%s", GK3W_ID_ANDROID);
        e->boot_conf = gk3w_boot_conf(others, 0);
        return;
    }
    e->boot_conf = e->boot_conf_buf;
}

int gk3w_ei_scan(gk3w_ei *e, const gk3w_efs *fs, gk3w_touched t)
{
    const gk3w_bootset *bs = e->bs;
    scan_ctx s;
    uint8_t *cur = NULL, *w = NULL, *bak = NULL, *bc = NULL;
    size_t cur_len = 0, w_len = 0, bak_len = 0, bc_len = 0;
    const char *bad_file = NULL;
    char p[GK3W_REL_MAX + 16], bc_id[GK3W_ID_MAX + 1];
    int r, rc = -1, others, bc_partial = 0, bc_default = 0, bc_ours = 0, sd_live, visor_live, bc_unused;
    memset(&s, 0, sizeof s);
    s.e = e;

    /* 回落路径、Windows 启动管理器、已有的备份：在而读不了就不装（不能跳过备份再去覆盖它） */
    {
        const char *rels[3] = {FALLBACK, BOOTMGFW, FALLBACK_BAK};
        uint8_t **bufs[3] = {&cur, &w, &bak};
        size_t *lens[3] = {&cur_len, &w_len, &bak_len};
        for (int i = 0; i < 3; i++)
            if ((r = fs->read(fs->ctx, rels[i], bufs[i], lens[i], FILE_MAX)) < 0) {
                bad_file = rels[i];
                goto unreadable;
            }
    }
    e->windows = w != NULL;
    e->has_fallback = cur != NULL;
    /* bootmgr 不把 ESP 上更新的第一级（OTA 的 postinstall 写的，第一级 ABI 比随带的大）换成随带的：旧的第一级不认新 ROM 的
     * 第二级，会把那一槽标为不可启动、退回旧槽。安装（apply）照换：它把同一个 boot.img 写进两槽、重设 misc，盘上的都是
     * 随带的第一级认得的。读不了就照旧换（修复引导要能换掉坏了的第一级） */
    if (e->mode == GK3W_EI_BOOTMGR) {
        uint8_t *s1 = NULL;
        size_t sl = 0;
        unsigned abi = 0;
        r = fs->read(fs->ctx, STAGE1, &s1, &sl, FILE_MAX);
        if (r == 0)
            abi = stage1_abi(s1, sl);
        else if (r < 0)
            fs->log("ESP: cannot read EFI/gk3boot/gk3boot.efi to see its first-stage ABI; it is replaced");
        free(s1);
        if (abi > GK3_S1_ABI) {
            fs->log("ESP: EFI/gk3boot/gk3boot.efi is the first stage of a newer installer (first-stage ABI %u, this installer's is %u)",
                    abi, (unsigned)GK3_S1_ABI);
            fs->fail(fs->ctx, t, "bootimg-newer-gk3boot", STAGE1,
                     "the gk3boot first stage on the EFI system partition is newer than this installer's (see the log): use a newer "
                     "version of the installer to repair the boot files (disk not touched)");
            goto out;
        }
    }
    if (fs->list(fs->ctx, "loader/entries", entries_cb, &s) < 0 || fs->list(fs->ctx, "EFI/Linux", uki_cb, &s) < 0) {
        bad_file = "loader/entries";
        goto unreadable;
    }
    check_entries(&s, fs);
    if (s.bad)
        goto nomem;
    e->foreign += s.uki;
    if ((r = gk3w_esp_android(fs)) < 0) {
        bad_file = "loader/entries";
        goto unreadable;
    }
    e->android = r;

    /* 回落路径的原件：要不要留成 .before-gaokun3 */
    switch (gk3w_install_backup_decide(cur, cur_len, w, w_len, bak, bak_len, bs->visor, bs->visor_len, bs->sd, bs->sd_len,
                                       e->foreign > 0)) {
    case GK3W_BK_REPLACE:
        fs->log("EFI/BOOT/BOOTAA64.EFI now holds another system's boot loader, and its .before-gaokun3 can go without loss: keeping the current file as .before-gaokun3 instead");
        /* fall through */
    case GK3W_BK_SAVE:
        e->fb_orig = malloc(cur_len ? cur_len : 1);
        if (!e->fb_orig)
            goto nomem;
        memcpy(e->fb_orig, cur, cur_len);
        e->fb_orig_len = cur_len;
        break;
    case GK3W_BK_CONFLICT:
        fs->fail(fs->ctx, t, "fallback-conflict", FALLBACK,
                 "EFI/BOOT/BOOTAA64.EFI holds another system's boot loader, and EFI/BOOT/BOOTAA64.EFI.before-gaokun3 holds a different one that is not Windows: installing would lose one of them (disk not touched)");
        goto out;
    case GK3W_BK_NONE:
        break;
    }
    e->aa_change = !same_bytes(cur, cur_len, bs->visor, bs->visor_len);
    /* LoaderConfigTimeout 只在原来的回落路径不是 Visor 时删：Visor 自己从不写它，回落路径上已是 Visor（只是另一个
     * 构建）时它是用户有意设的（例如在 Linux 里 bootctl set-timeout），留着；systemd-boot 菜单里按 +/-/t 留下的、或换过盘
     * 之后 NVRAM 里留着的旧值，在 Visor 下会盖过 boot.conf 的 autoboot，要删 */
    e->drop_timeout = e->aa_change && !(cur && gk3w_is_visor(cur, cur_len));
    /* 回落路径上正在用的是 systemd-boot（带它的版本标记，或与随带的那一份字节相同，同 gk3w_install_backup_decide）：
     * EFI/visor/boot.conf 这时没人读，它的 default= 不算原来的默认项。是 Visor（不论哪个构建）：它每次开机
     * 都读 boot.conf */
    sd_live = cur && (gk3w_is_systemd_boot(cur, cur_len) || same_bytes(cur, cur_len, bs->sd, bs->sd_len));
    visor_live = cur && gk3w_is_visor(cur, cur_len);

    /* 已有的 boot.conf：不是我们写的就留成 .before-gaokun3（已有备份时不覆盖备份）。空的或只是我们正文的前缀：我们
     * 自己没写完的（不能当成用户的原件留下来，卸载时再被换回去），照写完整的正文 */
    if ((r = fs->read(fs->ctx, GK3W_BOOT_CONF_REL, &bc, &bc_len, 1u << 20)) < 0) {
        bad_file = GK3W_BOOT_CONF_REL;
        goto unreadable;
    }
    if (bc) {
        bc_partial = gk3w_is_partial_boot_conf(bc, bc_len);
        bc_default = !bc_partial && gk3w_boot_conf_default(bc, bc_len, bc_id);
        bc_ours = !bc_partial && gk3w_is_our_boot_conf(bc, bc_len);
    }
    /* boot.conf 的 default= 有没有在用。回落路径上是 systemd-boot：没有（BC_SD_LIVE）。既不是 systemd-boot
     * 也不是 Visor（Windows 修复引导之后、不在了、别的引导程序）：boot.conf 是 Visor 上一次在回落路径上时读的那份；但它是
     * 我们写的、而盘上又有清理要删的旧布局 Android 条目时，Visor 之后被旧安装器换下过（降级时旧安装器重装会写回旧布局
     * 与 systemd-boot，EFI/visor/ 原样留下），这份已经过时（BC_STALE）。我们写 boot.conf 之前总是先删掉这些条目（安装与
     * bootmgr 都先清理、再写 boot.conf；新 ROM 的 HAL 与旧 ROM 在新布局上都不写它们），media 只在没有 Android 条目的盘上
     * 写它。只有已认定过时（bc_early）时 bootmgr 先写好新的 boot.conf 再删：在这两步之间中断，重跑时仍判为过时，EFI 变量
     * 还没删，loader.conf 里我们的 default 行换成了 default gk3-android.conf（换算出的同样是 Android），换算出的默认项
     * 相同。除此之外两者并存只能是之后又有旧安装器写过 ESP。用户自己的 boot.conf 看不出用户的 Visor 是不是最后在用的，
     * 照旧沿用 */
    bc_unused = !bc_default ? BC_IN_USE : sd_live ? BC_SD_LIVE : !visor_live && bc_ours && s.old_android ? BC_STALE : BC_IN_USE;
    if (bc_partial)
        fs->log("EFI/visor/boot.conf is an unfinished copy of ours (%zu bytes): rewritten, not kept as .before-gaokun3", bc_len);
    else if (bc && !gk3w_is_our_boot_conf(bc, bc_len)) {
        if ((r = fs->kind(fs->ctx, BOOT_CONF_BAK)) < 0) {
            bad_file = BOOT_CONF_BAK;
            goto unreadable;
        }
        if (!r) {
            e->bc_orig = bc, e->bc_orig_len = bc_len, bc = NULL;
        }
    }
    others = !e->fresh && gk3w_esp_others(e->windows, e->foreign, 0);
    if (e->mode == GK3W_EI_BOOTMGR) {
        bootmgr_default(e, fs, &s.keep, &s.ukis, &s.sd_ukis, bc_default && bc_unused == BC_IN_USE ? bc_id : NULL, bc_partial, bc_unused,
                        others);
        /* 过时的 boot.conf：删旧条目之前先换成新写的。旧条目删掉之后它就认不出过时了，删掉之后、写 Visor 的资源与
         * boot.conf 之前中断，再重跑会沿用它的 default= */
        e->bc_early = bc_unused == BC_STALE;
    } else {
        e->boot_conf = e->mode == GK3W_EI_MEDIA ? gk3w_boot_conf(1, 1) : gk3w_boot_conf(others, e->default_windows);
    }

    if (e->mode != GK3W_EI_MEDIA) {
        /* gk3-android.conf 之后照写（内容不同就写），这里只确认查得了它在不在：查不了就不动盘 */
        if (fs->kind(fs->ctx, GK3W_ANDROID_ENTRY_REL) < 0) {
            bad_file = GK3W_ANDROID_ENTRY_REL;
            goto unreadable;
        }
        /* loader.conf 里我们写的 default 行（以前的安装器与 ROM v1.0.0 的 HAL 写的，或上一次清理中断时改成的
         * default gk3-android.conf）：同 HAL 的迁移清理，删条目之前改成 default gk3-android.conf，删完之后再删掉
         * （gk3w_loader_conf_edit）。查不了就不动盘：不能不管这一行就删条目 */
        if (!e->fresh) {
            uint8_t *lc = NULL;
            size_t ll = 0;
            if ((r = fs->read(fs->ctx, LOADER_CONF, &lc, &ll, 1u << 20)) < 0) {
                bad_file = LOADER_CONF;
                goto unreadable;
            }
            if (r == 0 && gk3w_loader_conf_edit(lc, ll, 1, NULL, NULL)) {
                if (!(e->lc_mid = malloc(ll))) {
                    free(lc);
                    goto nomem;
                }
                gk3w_loader_conf_edit(lc, ll, 1, e->lc_mid, &e->lc_mid_len);
            }
            if (r == 0 && gk3w_loader_conf_edit(lc, ll, 0, NULL, NULL)) {
                const uint8_t *from = e->lc_mid ? e->lc_mid : lc;
                size_t fl = e->lc_mid ? e->lc_mid_len : ll;
                if (!(e->lc_end = malloc(fl))) {
                    free(lc);
                    goto nomem;
                }
                gk3w_loader_conf_edit(from, fl, 0, e->lc_end, &e->lc_end_len);
            }
            free(lc);
        }
        /* ROM v1.0.0 的 HAL 部署的版本目录 EFI/gk3boot/<版本>/（以前的入口 gk3boot.efi 与执行端 fastboot.img）：第一级从
         * boot_x 的 second 段加载第二级，不再有程序读它们，清理时删掉。用户自己的条目（删掉我们的条目之后还在的 .conf）
         * 引用的版本目录留着（kept_entry_refs） */
        if (fs->list(fs->ctx, "EFI/gk3boot", vers_cb, &s) < 0) {
            bad_file = "EFI/gk3boot";
            goto unreadable;
        }
        if (s.bad)
            goto nomem;
        for (size_t i = 0; i < s.vers.n; i++) {
            const char *v = s.vers.names[i];
            char ref[GK3W_REL_MAX + 16];
            snprintf(p, sizeof p, "EFI/gk3boot/%s", v);
            snprintf(ref, sizeof ref, "/EFI/gk3boot/%s/", v);
            if (!kept_entry_refs(&s, fs, ref, p) && rel_add(&e->rmd, &e->n_rmd, &e->cap_rmd, p))
                goto nomem;
        }
        /* 旧布局的内核与救援系统：ESP 根目录下每一个 32 位十六进制的目录 <machine-id>/ 里的 android/ 与 rescue/，不分哪一个是
         * 本机的（同 HAL 的迁移清理）。留下的条目引用其中的文件时，那个目录留着（判断同版本目录）。这次要删其中的目录、
         * <machine-id>/ 里又没有别的东西时连它一起删，同 HAL 与卸载；本来就空着的、或只有别的东西的 <machine-id>/ 不动，例如
         * 别的发行版用 kernel-install 装的 <machine-id>/<内核版本>/（kernel-install 还据 <machine-id>/ 是否存在判断用不用
         * BLS 布局） */
        if (!e->fresh) {
            if (fs->list(fs->ctx, "", mids_cb, &s) < 0) {
                bad_file = "";
                goto unreadable;
            }
            if (s.bad)
                goto nomem;
            for (size_t m = 0; m < s.mids.n; m++) {
                static const char *const sub[2] = {"android", "rescue"};
                const char *mid = s.mids.names[m];
                int del[2] = {0, 0}, kept = 0, other = 0;
                for (int i = 0; i < 2; i++) {
                    char ref[GK3W_REL_MAX + 16];
                    snprintf(p, sizeof p, "%s/%s", mid, sub[i]);
                    if ((r = fs->kind(fs->ctx, p)) < 0) {
                        bad_file = p;
                        goto unreadable;
                    }
                    if (r != 2)
                        continue;
                    snprintf(ref, sizeof ref, "/%s/%s/", mid, sub[i]);
                    if (kept_entry_refs(&s, fs, ref, p))
                        kept = 1;
                    else
                        del[i] = 1;
                }
                if (!del[0] && !del[1])
                    continue;
                /* 只有要删其中的目录时才需要知道 <machine-id>/ 里还有没有别的东西：用不上时不列，它读到一半出错也不该挡住安装 */
                if (fs->list(fs->ctx, mid, mid_others_cb, &other) < 0) {
                    bad_file = mid;
                    goto unreadable;
                }
                if (!kept && !other) {
                    if (rel_add(&e->rmd, &e->n_rmd, &e->cap_rmd, mid))
                        goto nomem;
                    continue;
                }
                for (int i = 0; i < 2; i++) {
                    snprintf(p, sizeof p, "%s/%s", mid, sub[i]);
                    if (del[i] && rel_add(&e->rmd, &e->n_rmd, &e->cap_rmd, p))
                        goto nomem;
                }
            }
        }
    }

    /* 空间：要写的文件（同名的只算变大的部分）、要留的原件，改名写入时 .tmp 与旧文件同时占着的 */
    {
        int64_t need = 256;
        need += delta(fs, FALLBACK, bs->visor_len);
        if (cur && e->aa_change)
            need += (int64_t)cur_len / 1024 + 4;
        if (e->fb_orig)
            need += (int64_t)e->fb_orig_len / 1024 + 4;
        for (size_t i = 0; i < bs->n_assets; i++) {
            snprintf(p, sizeof p, "EFI/visor/%s", bs->assets[i].rel);
            need += delta(fs, p, bs->assets[i].len);
        }
        need += delta(fs, GK3W_BOOT_CONF_REL, strlen(e->boot_conf)) +
                replaced(fs, GK3W_BOOT_CONF_REL, (const uint8_t *)e->boot_conf, strlen(e->boot_conf));
        if (e->bc_orig)
            need += (int64_t)e->bc_orig_len / 1024 + 4;
        /* 两次改写不同时占着：按先写的那一次算 */
        if (e->lc_mid || e->lc_end)
            need += e->lc_mid ? replaced(fs, LOADER_CONF, e->lc_mid, e->lc_mid_len) : replaced(fs, LOADER_CONF, e->lc_end, e->lc_end_len);
        if (e->mode != GK3W_EI_MEDIA) {
            need += delta(fs, STAGE1, bs->s1_len) + replaced(fs, STAGE1, bs->s1, bs->s1_len);
            need += delta(fs, GK3W_ANDROID_ENTRY_REL, strlen(gk3w_android_entry)) +
                    replaced(fs, GK3W_ANDROID_ENTRY_REL, (const uint8_t *)gk3w_android_entry, strlen(gk3w_android_entry));
        }
        e->need_kib = need;
    }
    rc = 0;
    goto out;
unreadable:
    fs->fail(fs->ctx, t, "esp-unreadable", bad_file,
             t == GK3W_TOUCHED_YES ? "cannot read a file on the EFI system partition that must be checked or backed up first"
                                   : "cannot read a file on the EFI system partition that must be checked or backed up first (disk not touched)");
    goto out;
nomem:
    fs->fail(fs->ctx, t, "nomem", "", "out of memory");
out:
    free(cur);
    free(w);
    free(bak);
    free(bc);
    free(s.keep.names);
    free(s.check.names);
    free(s.vers.names);
    free(s.mids.names);
    free(s.ukis.names);
    free(s.sd_ukis.names);
    return rc;
}

int gk3w_ei_space(const gk3w_ei *e, const gk3w_efs *fs, uint64_t esp_size_mib, int reinstall, gk3w_touched t)
{
    gk3w_esp_space sp;
    gk3w_esp_check ck;
    gk3w_line l = {0};
    sp.esp_size_mib = esp_size_mib;
    sp.free_kib = fs->free_kib(fs->ctx);
    sp.need_kib = e->need_kib;
    sp.windows = e->windows;
    sp.reinstall = reinstall;
    if (sp.free_kib < 0)
        return fs->fail(fs->ctx, t, "esp-mount", "", "cannot read the free space of the EFI system partition (disk not touched)");
    fs->log("ESP: %lld KiB to write (net of files overwritten), %lld MiB free; Windows boot manager present: %s",
            (long long)e->need_kib, (long long)(sp.free_kib / 1024), e->windows ? "yes" : "no");
    ck = gk3w_esp_space_check(&sp);
    if (ck == GK3W_ESP_OK)
        return 0;
    /* 界面按这些字段写出差多少 */
    gk3w_line_begin(&l, "ERR");
    gk3w_line_kv(&l, "code", gk3w_esp_check_code(ck));
    switch (ck) {
    case GK3W_ESP_TOO_SMALL:
        gk3w_line_u64(&l, "size_mib", sp.esp_size_mib);
        gk3w_line_u64(&l, "min_mib", GK3W_ESP_MIN_SIZE_MIB);
        break;
    case GK3W_ESP_FULL:
        gk3w_line_u64(&l, "need_mib", (uint64_t)(sp.need_kib + 1023) / 1024);
        gk3w_line_u64(&l, "free_mib", (uint64_t)sp.free_kib / 1024);
        break;
    case GK3W_ESP_FULL_MIN:
        gk3w_line_u64(&l, "need_mib", reinstall ? GK3W_ESP_REINSTALL_NEED_MIB : GK3W_ESP_NEED_MIB);
        gk3w_line_u64(&l, "free_mib", (uint64_t)sp.free_kib / 1024);
        break;
    case GK3W_ESP_OTA_ROOM:
        gk3w_line_u64(&l, "left_mib", (uint64_t)((sp.free_kib - sp.need_kib) > 0 ? (sp.free_kib - sp.need_kib) / 1024 : 0));
        break;
    case GK3W_ESP_WIN_RESERVE: {
        int64_t left = sp.free_kib - sp.need_kib - (int64_t)GK3W_ESP_OTA_NEED_KIB;
        gk3w_line_u64(&l, "left_mib", (uint64_t)(left > 0 ? left / 1024 : 0));
        gk3w_line_u64(&l, "need_mib", GK3W_ESP_WIN_RESERVE_KIB / 1024);
        break;
    }
    default:
        break;
    }
    gk3w_fail(&l, t, "not enough space on the EFI system partition (see the code; disk not touched)");
    gk3w_line_free(&l);
    return -1;
}

/* ── 写 ── */

/* 测试：GK3_TEST_ESP_STOP=<步骤> 时做完这一步就停（容器测试检查每一步之后断电的情形） */
static int stop_after(const gk3w_efs *fs, const char *step)
{
    const char *s = getenv("GK3_TEST_ESP_STOP");
    if (!s || strcmp(s, step))
        return 0;
    fs->log("test: stopping after step %s (GK3_TEST_ESP_STOP)", step);
    fs->fail(fs->ctx, GK3W_TOUCHED_YES, "test-stop", step, "stopped after this step for a test (GK3_TEST_ESP_STOP)");
    return 1;
}

/* 同一个文件写过两次（loader.conf：先改 default 行，删完条目再删掉它）只记最后一次：比对的是介质上最后的内容 */
static int note_written(gk3w_ei *e, const char *rel, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < e->n_written; i++)
        if (!strcmp(e->written[i].rel, rel)) {
            e->written[i].data = data;
            e->written[i].len = len;
            return 0;
        }
    if (e->n_written == e->cap_written) {
        size_t c = e->cap_written ? e->cap_written * 2 : 32;
        gk3w_efile *nw = realloc(e->written, c * sizeof *nw);
        if (!nw)
            return -1;
        e->written = nw;
        e->cap_written = c;
    }
    snprintf(e->written[e->n_written].rel, GK3W_REL_MAX, "%s", rel);
    e->written[e->n_written].data = data;
    e->written[e->n_written].len = len;
    e->n_written++;
    return 0;
}

/* 写一个文件（字节相同就不写）。replace：.tmp 再改名。返回 1 写了、0 本来就是、-1 失败（已报 ERR） */
static int put(gk3w_ei *e, const gk3w_efs *fs, const char *rel, const uint8_t *data, size_t len, int replace)
{
    if (file_same(fs, rel, data, len))
        return 0;
    if ((replace ? fs->replace : fs->write)(fs->ctx, rel, data, len))
        return fs->fail(fs->ctx, GK3W_TOUCHED_YES, "esp-write", rel, "writing the EFI system partition failed: out of space, or a media error");
    if (note_written(e, rel, data, len))
        return fs->fail(fs->ctx, GK3W_TOUCHED_YES, "nomem", rel, "out of memory");
    return 1;
}

/* 把 ESP 上已做的改动全部写到介质。清理旧布局的删除之后马上调用：各文件写入时的刷写只管写的文件与它所在的目录，
 * 删掉旧条目的 loader/entries 的目录项不在其中，FAT 里释放的簇却会随之后写入的文件一起写到介质；不先写一次，断电后
 * 介质上可能是回落路径已是 Visor、旧条目还列在 loader/entries 里，而它们引用的簇已被别的文件占用，Visor 按标题把
 * 它们与 gk3-android.conf 并成一组，可能选中坏掉的那个（换上 Visor 之前，旧条目必须已从介质上删掉） */
static int flush_esp(const gk3w_efs *fs)
{
    if (fs->flush(fs->ctx))
        return fs->fail(fs->ctx, GK3W_TOUCHED_YES, "esp-write", "", "writing the changes on the EFI system partition to the disk failed (a media error)");
    return 0;
}

/* 清理的第一步：loader.conf 里我们写的 default 行改成 default gk3-android.conf（.tmp 再改名，其余字节不动），整个写到
 * 介质之后才删条目：vfat 不保证目录项写到介质的先后，删除可能先于改名到盘 */
static int retarget_default(gk3w_ei *e, const gk3w_efs *fs)
{
    if (!e->lc_mid)
        return 0;
    if (put(e, fs, LOADER_CONF, e->lc_mid, e->lc_mid_len, 1) < 0 || flush_esp(fs))
        return -1;
    fs->log("ESP: loader/loader.conf: our default line now names gk3-android.conf, the rest unchanged");
    return 0;
}

/* 清理的最后一步（条目与目录都删完、写到介质之后）：删掉 loader.conf 里的这一行 */
static int strip_default(gk3w_ei *e, const gk3w_efs *fs)
{
    if (!e->lc_end)
        return 0;
    if (put(e, fs, LOADER_CONF, e->lc_end, e->lc_end_len, 1) < 0)
        return -1;
    fs->log("ESP: removed our default line from loader/loader.conf, the rest unchanged");
    return 0;
}

/* 清理：旧布局的条目、内核与救援目录、以前的版本目录 */
static int cleanup(gk3w_ei *e, const gk3w_efs *fs)
{
    /* 条目在目录之前：中途断电时不留下指向已删目录的条目 */
    for (size_t i = 0; i < e->n_del; i++) {
        if (fs->remove(fs->ctx, e->del[i]))
            return fs->fail(fs->ctx, GK3W_TOUCHED_YES, "esp-write", e->del[i], "cannot delete an old boot entry or file");
        fs->log("ESP: deleted %s", e->del[i]);
    }
    for (size_t i = 0; i < e->n_rmd; i++) {
        if (fs->rmtree(fs->ctx, e->rmd[i]))
            return fs->fail(fs->ctx, GK3W_TOUCHED_YES, "esp-write", e->rmd[i], "cannot delete an old directory on the EFI system partition");
        fs->log("ESP: deleted %s/", e->rmd[i]);
    }
    return 0;
}

static int backup_fallback(gk3w_ei *e, const gk3w_efs *fs)
{
    if (!e->fb_orig)
        return 0;
    if (put(e, fs, FALLBACK_BAK, e->fb_orig, e->fb_orig_len, 1) < 0)
        return -1;
    fs->log("backed up the original EFI/BOOT/BOOTAA64.EFI as EFI/BOOT/BOOTAA64.EFI.before-gaokun3");
    return 0;
}

static int backup_boot_conf(gk3w_ei *e, const gk3w_efs *fs)
{
    if (!e->bc_orig)
        return 0;
    if (put(e, fs, BOOT_CONF_BAK, e->bc_orig, e->bc_orig_len, 1) < 0)
        return -1;
    fs->log("backed up the existing EFI/visor/boot.conf (not written by this installer) as EFI/visor/boot.conf.before-gaokun3");
    return 0;
}

static int write_stage1(gk3w_ei *e, const gk3w_efs *fs)
{
    int r = put(e, fs, STAGE1, e->bs->s1, e->bs->s1_len, 1);
    if (r >= 0)
        fs->log("ESP: first stage EFI/gk3boot/gk3boot.efi %s", r ? "written" : "already in place");
    return r < 0 ? -1 : 0;
}

/* Android 的条目与 boot.conf 都写 .tmp 再改名：原地截断写入时断电会留下空的或半截的文件，外层就进不了 Android，或者
 * Visor 按缺省配置运行（自动修复回落路径），半截的 boot.conf 还会被下一次扫描当成用户的原件留下来 */
static int write_entry(gk3w_ei *e, const gk3w_efs *fs)
{
    int r = put(e, fs, GK3W_ANDROID_ENTRY_REL, (const uint8_t *)gk3w_android_entry, strlen(gk3w_android_entry), 1);
    if (r >= 0)
        fs->log("ESP: %s %s", GK3W_ANDROID_ENTRY_REL, r ? "written" : "already in place");
    return r < 0 ? -1 : 0;
}

static int write_assets(gk3w_ei *e, const gk3w_efs *fs)
{
    char p[GK3W_REL_MAX + 16];
    unsigned wrote = 0;
    for (size_t i = 0; i < e->bs->n_assets; i++) {
        int r;
        snprintf(p, sizeof p, "EFI/visor/%s", e->bs->assets[i].rel);
        if ((r = put(e, fs, p, e->bs->assets[i].data, e->bs->assets[i].len, 0)) < 0)
            return -1;
        wrote += (unsigned)r;
    }
    fs->log("ESP: Visor resources in EFI/visor/: %u written, %u already in place", wrote, (unsigned)e->bs->n_assets - wrote);
    return 0;
}

static int write_boot_conf(gk3w_ei *e, const gk3w_efs *fs)
{
    int r = put(e, fs, GK3W_BOOT_CONF_REL, (const uint8_t *)e->boot_conf, strlen(e->boot_conf), 1), autoboot = 0;
    char id[GK3W_ID_MAX + 1] = "?";
    (void)gk3w_boot_conf_parse((const uint8_t *)e->boot_conf, strlen(e->boot_conf), &autoboot, id);
    if (r >= 0)
        fs->log("ESP: EFI/visor/boot.conf %s (%s, default entry %s)", r ? "written" : "already in place",
                autoboot ? "no menu" : "menu with countdown", id);
    return r < 0 ? -1 : 0;
}

/* 回落路径换成 Visor：.tmp 再改名；字节相同不写（BitLocker 量的是固件每次加载的这个文件） */
static int write_visor(gk3w_ei *e, const gk3w_efs *fs)
{
    int r = put(e, fs, FALLBACK, e->bs->visor, e->bs->visor_len, 1);
    if (r >= 0)
        fs->log(r ? "ESP: EFI/BOOT/BOOTAA64.EFI is now Visor" : "ESP: EFI/BOOT/BOOTAA64.EFI is already this Visor, not rewritten");
    return r < 0 ? -1 : 0;
}

#define STEP(call, name)                                                                                                   \
    do {                                                                                                                   \
        if ((call) || stop_after(fs, name))                                                                                \
            return -1;                                                                                                     \
    } while (0)

int gk3w_ei_run(gk3w_ei *e, const gk3w_efs *fs, gk3w_ei_part part)
{
    switch (e->mode) {
    case GK3W_EI_APPLY:
        if (part != GK3W_EI_VISOR_FIRST) {
            STEP(retarget_default(e, fs), "apply-loader-conf");
            STEP(cleanup(e, fs) || flush_esp(fs), "apply-cleanup");
            STEP(strip_default(e, fs), "apply-loader-strip");
            STEP(backup_fallback(e, fs) || backup_boot_conf(e, fs), "apply-backup");
            STEP(write_stage1(e, fs), "apply-stage1");
            STEP(write_entry(e, fs), "apply-entry");
        }
        if (part != GK3W_EI_REST) {
            if (part == GK3W_EI_VISOR_FIRST && (backup_fallback(e, fs) || backup_boot_conf(e, fs)))
                return -1;
            STEP(write_assets(e, fs), "apply-assets");
            STEP(write_boot_conf(e, fs), "apply-boot-conf");
            STEP(write_visor(e, fs), "apply-visor");
        }
        break;
    case GK3W_EI_BOOTMGR:
        STEP(write_stage1(e, fs), "bootmgr-stage1");
        /* 同安装：内容不同就写（已有的可能是空的、半截的或改过的），清理删掉旧条目之后旧外层只能经它启动 Android */
        STEP(write_entry(e, fs), "bootmgr-entry");
        STEP(retarget_default(e, fs), "bootmgr-loader-conf");
        /* boot.conf 过时（bc_early）：删旧条目之前先写好新的（.tmp 再改名，已写到介质），下一步见到相同的就不再写。删掉之后
         * 那份过时的就认不出来了，在这里中断再重跑时会被沿用 */
        STEP((e->bc_early && write_boot_conf(e, fs)) || cleanup(e, fs) || flush_esp(fs), "bootmgr-cleanup");
        STEP(strip_default(e, fs), "bootmgr-loader-strip");
        STEP(backup_boot_conf(e, fs) || write_assets(e, fs) || write_boot_conf(e, fs), "bootmgr-boot-conf");
        STEP(backup_fallback(e, fs) || write_visor(e, fs), "bootmgr-visor");
        break;
    case GK3W_EI_MEDIA:
        if (backup_fallback(e, fs) || backup_boot_conf(e, fs) || write_assets(e, fs) || write_boot_conf(e, fs) || write_visor(e, fs))
            return -1;
        break;
    default:
        return -1;
    }
    /* 最后整个再写一次到介质：Windows 没有卸下重挂再比对这一步，命令结束时目录项与 FAT 不能还留在缓存里 */
    return flush_esp(fs);
}

void gk3w_ei_free(gk3w_ei *e)
{
    free(e->fb_orig);
    free(e->bc_orig);
    free(e->lc_mid);
    free(e->lc_end);
    e->lc_mid = e->lc_end = NULL;
    e->lc_mid_len = e->lc_end_len = 0;
    free(e->del);
    free(e->rmd);
    free(e->written);
    e->fb_orig = e->bc_orig = NULL;
    e->del = e->rmd = NULL;
    e->written = NULL;
    e->n_del = e->n_rmd = e->n_written = 0;
    e->cap_del = e->cap_rmd = e->cap_written = 0;
}
