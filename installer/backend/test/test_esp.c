/* 主机单测：往 ESP 上装新布局的步骤（../src/espinst.c）。ESP 是临时目录，文件操作用一份最简单的 POSIX 实现（与
 * gk3l 的 src/linux/espfs.c 分开写，FAT 上的真实情形由容器测试 test/linux/test-live.sh 覆盖）。make test 用
 * ASan/UBSan 跑。
 *
 * 每个场景先摆好一棵 ESP 目录树，跑完逐个文件比对；每一步之后中止（GK3_TEST_ESP_STOP）时检查断电的不变式：回落路径
 * 没变，或者回落路径上的 Visor 经 gk3-android.conf 能启动随带的第一级（第二级在 boot_x 的 second 段里，不在 ESP 上：
 * 安装与只换启动管理器在写 ESP 之前就确认过，见 test_main.c 的 test_s2_check）。
 *
 * 同一份源码也编成 Windows 程序（make win-test-esp → build/x64/test_esp.exe，在 Windows 上直接运行，不要管理员权限）：
 * 那时被测的步骤用 gk3w 的 Win32 文件操作（src/win/espw.c 的 gk3w_wefs），在 %TEMP% 下的目录里跑同样的场景；另测
 * Windows 卸载对 ESP 做的事（src/win/uninst.h：新布局、写入本机磁盘的安装介质、有 foreign、装之前已有 boot.conf、装之前
 * 的 boot.conf 是我们没写完的、旧布局）。 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gk3core.h"

#include "../src/esp.h"
#include "../src/espinst.h"

#ifdef _WIN32
#include <direct.h>
#include <windows.h>

#include <sddl.h>

#include "../src/win/espw.h"
#include "../src/win/uninst.h"
#define mkdir(p, m) _mkdir(p)
#define lstat stat
static int setenv(const char *k, const char *v, int o)
{
    (void)o;
    return _putenv_s(k, v);
}
static int unsetenv(const char *k)
{
    return _putenv_s(k, "");
}
#endif

static int g_fail, g_run;

#define CHECK(c)                                                              \
    do {                                                                      \
        g_run++;                                                              \
        if (!(c)) {                                                           \
            g_fail++;                                                         \
            fprintf(stderr, "%s:%d: FAIL: %s\n", __FILE__, __LINE__, #c);     \
        }                                                                     \
    } while (0)

/* ── 一份最简单的 gk3w_efs：根是一个本地目录 ── */

typedef struct {
    gk3w_efs fs;
    char root[512];
    char last_code[64];         /* 最近一次 fail 的 code */
} tfs;

static void tpath(const tfs *t, const char *rel, char *out, size_t cap)
{
    snprintf(out, cap, rel && *rel ? "%s/%s" : "%s", t->root, rel);
}

static int mkdirs(const char *dir)
{
    char p[1024];
    size_t n = strlen(dir);
    if (n >= sizeof p)
        return -1;
    memcpy(p, dir, n + 1);
    for (size_t i = 1; i <= n; i++)
        if (p[i] == '/' || !p[i]) {
            char c = p[i];
            p[i] = 0;
            if (mkdir(p, 0755) && errno != EEXIST)
                return -1;
            p[i] = c;
        }
    return 0;
}

static int write_all(const char *p, const uint8_t *d, size_t n)
{
    char dir[1024], *s;
    FILE *f;
    snprintf(dir, sizeof dir, "%s", p);
    if ((s = strrchr(dir, '/'))) {
        *s = 0;
        if (mkdirs(dir))
            return -1;
    }
    if (!(f = fopen(p, "wb")))
        return -1;
    if (n && fwrite(d, 1, n, f) != n) {
        fclose(f);
        return -1;
    }
    return fclose(f) ? -1 : 0;
}

static int t_read(void *ctx, const char *rel, uint8_t **data, size_t *len, size_t max)
{
    char p[1024];
    struct stat st;
    FILE *f;
    tpath(ctx, rel, p, sizeof p);
    *data = NULL;
    *len = 0;
    if (stat(p, &st))
        return errno == ENOENT || errno == ENOTDIR ? 1 : -1;
    if (!S_ISREG(st.st_mode) || (size_t)st.st_size > max)
        return -1;
    if (!(f = fopen(p, "rb")))
        return -1;
    *data = malloc(st.st_size ? (size_t)st.st_size : 1);
    if (!*data || fread(*data, 1, (size_t)st.st_size, f) != (size_t)st.st_size) {
        fclose(f);
        free(*data);
        *data = NULL;
        return -1;
    }
    fclose(f);
    *len = (size_t)st.st_size;
    return 0;
}

static int t_kind(void *ctx, const char *rel)
{
    char p[1024];
    struct stat st;
    tpath(ctx, rel, p, sizeof p);
    if (stat(p, &st))
        return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
    return S_ISDIR(st.st_mode) ? 2 : 1;
}

static int64_t t_size(void *ctx, const char *rel)
{
    char p[1024];
    struct stat st;
    tpath(ctx, rel, p, sizeof p);
    return stat(p, &st) || !S_ISREG(st.st_mode) ? -1 : (int64_t)st.st_size;
}

static int t_list(void *ctx, const char *rel, int (*cb)(void *arg, const char *name, int is_dir), void *arg)
{
    char p[1024], q[1400];
    DIR *d;
    struct dirent *de;
    int r = 0;
    tpath(ctx, rel, p, sizeof p);
    if (!(d = opendir(p)))
        return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
    while (!r && (de = readdir(d))) {
        struct stat st;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        snprintf(q, sizeof q, "%s/%s", p, de->d_name);
        r = cb(arg, de->d_name, !stat(q, &st) && S_ISDIR(st.st_mode));
    }
    closedir(d);
    return r;
}

static int t_write(void *ctx, const char *rel, const uint8_t *data, size_t len)
{
    char p[1024];
    tpath(ctx, rel, p, sizeof p);
    return write_all(p, data, len);
}

static int t_replace(void *ctx, const char *rel, const uint8_t *data, size_t len)
{
    char p[1024], tmp[1100];
    tpath(ctx, rel, p, sizeof p);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    return write_all(tmp, data, len) || rename(tmp, p) ? -1 : 0;
}

static int t_remove(void *ctx, const char *rel)
{
    char p[1024];
    tpath(ctx, rel, p, sizeof p);
    return unlink(p) && errno != ENOENT ? -1 : 0;
}

static int rm_rf(const char *p)
{
    struct stat st;
    DIR *d;
    struct dirent *de;
    if (lstat(p, &st))
        return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode))
        return unlink(p);
    if (!(d = opendir(p)))
        return -1;
    while ((de = readdir(d))) {
        char q[1400];
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        snprintf(q, sizeof q, "%s/%s", p, de->d_name);
        if (rm_rf(q)) {
            closedir(d);
            return -1;
        }
    }
    closedir(d);
    return rmdir(p);
}

static int t_rmtree(void *ctx, const char *rel)
{
    char p[1024];
    tpath(ctx, rel, p, sizeof p);
    return rm_rf(p);
}

static int t_flush(void *ctx)
{
    (void)ctx;
    return 0;
}

static int64_t t_free_kib(void *ctx)
{
    (void)ctx;
    return 200 * 1024;
}

static int t_fail(void *ctx, gk3w_touched t, const char *code, const char *rel, const char *human)
{
    tfs *x = ctx;
    snprintf(x->last_code, sizeof x->last_code, "%s", code);
    if (getenv("TEST_ESP_VERBOSE"))
        fprintf(stderr, "    ERR code=%s file=%s touched=%d: %s\n", code, rel, (int)t, human);
    return -1;
}

static void t_log(const char *fmt, ...)
{
    va_list ap;
    if (!getenv("TEST_ESP_VERBOSE"))
        return;
    va_start(ap, fmt);
    fprintf(stderr, "    ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static void tfs_init(tfs *t, const char *root)
{
    memset(t, 0, sizeof *t);
    snprintf(t->root, sizeof t->root, "%s", root);
    t->fs = (gk3w_efs){.ctx = t, .read = t_read, .kind = t_kind, .size = t_size, .list = t_list, .write = t_write,
                       .replace = t_replace, .remove = t_remove, .rmtree = t_rmtree, .flush = t_flush,
                       .free_kib = t_free_kib, .fail = t_fail, .log = t_log};
}

/* ── 测试数据 ── */

static char g_base[512];
static int g_seq;

/* 新的空目录 */
static void fresh_dir(char *out, size_t cap, const char *what)
{
    snprintf(out, cap, "%s/%s-%d", g_base, what, ++g_seq);
    rm_rf(out);
    mkdirs(out);
}

static void put(const char *root, const char *rel, const void *d, size_t n)
{
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    if (write_all(p, d, n))
        fprintf(stderr, "cannot write %s\n", p);
}

static void puts_(const char *root, const char *rel, const char *text)
{
    put(root, rel, text, strlen(text));
}

/* 文件名是 UTF-8、可能带 ASCII 以外字符的文件（rel 的上级目录已在）：Windows 上 fopen 按 ANSI 代码页解释路径，改用
 * _wfopen；删的时候同样（rm_rf 用的 readdir 也按 ANSI 代码页，删不掉这样的文件） */
static void put_u8(const char *root, const char *rel, const char *text)
{
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", root, rel);
#ifdef _WIN32
    {
        wchar_t w[1024];
        FILE *f = MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) ? _wfopen(w, L"wb") : NULL;
        if (!f || fputs(text, f) < 0 || fclose(f))
            fprintf(stderr, "cannot write %s\n", p);
    }
#else
    if (write_all(p, (const uint8_t *)text, strlen(text)))
        fprintf(stderr, "cannot write %s\n", p);
#endif
}

static void unput_u8(const char *root, const char *rel)
{
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", root, rel);
#ifdef _WIN32
    {
        wchar_t w[1024];
        if (MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024))
            _wunlink(w);
    }
#else
    unlink(p);
#endif
}

/* 文件内容与 want 相同（want 为 NULL：文件不存在） */
static int file_is(const char *root, const char *rel, const void *want, size_t n)
{
    tfs t;
    uint8_t *b = NULL;
    size_t len = 0;
    int r, ok;
    tfs_init(&t, root);
    r = t_read(&t, rel, &b, &len, 64u << 20);
    ok = want ? (r == 0 && len == n && !memcmp(b, want, n)) : r == 1;
    free(b);
    return ok;
}

static int text_is(const char *root, const char *rel, const char *want)
{
    return file_is(root, rel, want, want ? strlen(want) : 0);
}

/* rel 在不在（文件或目录） */
static int exists_in(const char *root, const char *rel)
{
    tfs t;
    tfs_init(&t, root);
    return t_kind(&t, rel) > 0;
}

/* 整棵树的文件清单（相对路径，排序，换行分隔） */
typedef struct {
    char buf[16384];
    size_t n;
} tree;

static int path_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void walk(const char *root, const char *rel, char **names, size_t *n, size_t cap)
{
    char p[1024];
    DIR *d;
    struct dirent *de;
    snprintf(p, sizeof p, rel[0] ? "%s/%s" : "%s", root, rel);
    if (!(d = opendir(p)))
        return;
    while ((de = readdir(d))) {
        char r[1024], q[1400];
        struct stat st;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        snprintf(r, sizeof r, rel[0] ? "%s/%s" : "%s%s", rel, de->d_name);
        snprintf(q, sizeof q, "%s/%s", root, r);
        if (stat(q, &st))
            continue;
        if (S_ISDIR(st.st_mode))
            walk(root, r, names, n, cap);
        else if (*n < cap)
            names[(*n)++] = strdup(r);
    }
    closedir(d);
}

static void tree_of(const char *root, tree *t)
{
    char *names[512];
    size_t n = 0;
    walk(root, "", names, &n, 512);
    qsort(names, n, sizeof *names, path_cmp);
    t->n = 0;
    t->buf[0] = 0;
    for (size_t i = 0; i < n; i++) {
        t->n += (size_t)snprintf(t->buf + t->n, sizeof t->buf - t->n, "%s\n", names[i]);
        free(names[i]);
    }
}

static int tree_is(const char *root, const char *const *want, size_t n)
{
    tree got;
    char exp[16384];
    size_t m = 0;
    const char *sorted[256];
    for (size_t i = 0; i < n; i++)
        sorted[i] = want[i];
    qsort(sorted, n, sizeof *sorted, path_cmp);
    exp[0] = 0;
    for (size_t i = 0; i < n; i++)
        m += (size_t)snprintf(exp + m, sizeof exp - m, "%s\n", sorted[i]);
    tree_of(root, &got);
    if (strcmp(got.buf, exp)) {
        fprintf(stderr, "  tree of %s:\n--- got\n%s--- want\n%s---\n", root, got.buf, exp);
        return 0;
    }
    return 1;
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

/* 整棵树的指纹：每个目录与文件的路径、文件的内容（与列出的先后无关）。空目录也算在内 */
static uint64_t tree_sum(const char *root, const char *rel)
{
    char p[1024];
    DIR *d;
    struct dirent *de;
    uint64_t sum = 0;
    snprintf(p, sizeof p, rel[0] ? "%s/%s" : "%s", root, rel);
    if (!(d = opendir(p)))
        return 0;
    while ((de = readdir(d))) {
        char r[1024], q[1400];
        struct stat st;
        uint64_t h = 0xcbf29ce484222325ull;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        snprintf(r, sizeof r, rel[0] ? "%s/%s" : "%s%s", rel, de->d_name);
        snprintf(q, sizeof q, "%s/%s", root, r);
        if (stat(q, &st))
            continue;
        h = fnv(h, r, strlen(r) + 1);
        if (S_ISDIR(st.st_mode)) {
            sum += fnv(h, "/", 1) + tree_sum(root, r);
        } else {
            tfs t;
            uint8_t *b = NULL;
            size_t n = 0;
            tfs_init(&t, root);
            if (!t_read(&t, r, &b, &n, 64u << 20))
                h = fnv(h, b, n);
            free(b);
            sum += h;
        }
    }
    closedir(d);
    return sum;
}

/* 假二进制：W / W0 Windows 启动管理器，SD 随带的 systemd-boot，SD2 用户自己的 systemd-boot，G 别的引导程序 */
static uint8_t W[512], SD[128], SD2[128], G[64];
static gk3w_bootset g_bs;
static const char VER[] = "0.4.0";

static size_t put_vs(uint8_t *b, const char *key, const char *val, int pad)
{
    size_t n = 0;
    for (const char *p = key;; p++) {
        b[n++] = (uint8_t)*p, b[n++] = 0;
        if (!*p)
            break;
    }
    for (int i = 0; i < pad; i++)
        b[n++] = 0;
    for (const char *p = val;; p++) {
        b[n++] = (uint8_t)*p, b[n++] = 0;
        if (!*p)
            break;
    }
    return n;
}

static uint8_t *bin(const char *text, size_t pad, size_t *len)
{
    size_t n = strlen(text) + pad + 2;
    uint8_t *b = malloc(n);
    memset(b, 0xa5, n);
    memcpy(b, "MZ", 2);
    memcpy(b + 2, text, strlen(text));
    *len = n;
    return b;
}

static void make_inputs(void)
{
    size_t n;
    char t[128];
    static const char *const icons[] = {"icons/linux.png", "icons/windows.png", "logo.png"};
    memset(W, 1, sizeof W);
    n = put_vs(W + 4, "CompanyName", "Microsoft Corporation", 0);
    put_vs(W + 4 + n, "FileDescription", "Boot Manager", 2);
    memset(SD, 3, sizeof SD);
    memcpy(SD + 4, "#### LoaderInfo: systemd-boot 257.13 ####", 41);
    memcpy(SD2, SD, sizeof SD);
    SD2[127] = 9;
    memset(G, 5, sizeof G);
    memset(&g_bs, 0, sizeof g_bs);
    g_bs.visor = bin("VISORFT1{\"v\":1} visor", 3000, &g_bs.visor_len);
    snprintf(g_bs.ver, sizeof g_bs.ver, "%s", VER);
    snprintf(t, sizeof t, " gk3boot-stage1 %s s1abi=%u", VER, GK3_S1_ABI);
    g_bs.s1 = bin(t, 1000, &g_bs.s1_len);
    g_bs.sd = malloc(sizeof SD);
    memcpy(g_bs.sd, SD, sizeof SD);
    g_bs.sd_len = sizeof SD;
    g_bs.assets = calloc(3, sizeof *g_bs.assets);
    for (int i = 0; i < 3; i++) {
        size_t l;
        snprintf(g_bs.assets[i].rel, sizeof g_bs.assets[i].rel, "%s", icons[i]);
        g_bs.assets[i].data = bin(icons[i], (size_t)i * 10, &l);
        g_bs.assets[i].len = l;
    }
    g_bs.n_assets = 3;
}

static const char MID[] = "0123456789abcdef0123456789abcdef";
static const char OMID[] = "fedcba9876543210fedcba9876543210";

/* 新布局装完的那一组文件（回落路径、boot.conf 另查）。第二级在 boot_x 里，ESP 上只有第一级 */
static const char *const NEW_FILES[] = {
    "EFI/BOOT/BOOTAA64.EFI", "EFI/visor/boot.conf", "EFI/visor/icons/linux.png", "EFI/visor/icons/windows.png",
    "EFI/visor/logo.png", "EFI/gk3boot/gk3boot.efi", "loader/entries/gk3-android.conf",
};
#define N_NEW (sizeof NEW_FILES / sizeof NEW_FILES[0])

/* 新布局都在 */
static int new_layout_ok(const char *root, const char *boot_conf)
{
    return file_is(root, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len) && text_is(root, "EFI/visor/boot.conf", boot_conf) &&
           file_is(root, "EFI/gk3boot/gk3boot.efi", g_bs.s1, g_bs.s1_len) && text_is(root, GK3W_ANDROID_ENTRY_REL, gk3w_android_entry) &&
           file_is(root, "EFI/visor/icons/windows.png", g_bs.assets[1].data, g_bs.assets[1].len) &&
           file_is(root, "EFI/visor/logo.png", g_bs.assets[2].data, g_bs.assets[2].len) && !exists_in(root, "EFI/visor/backgrounds");
}

/* ── 经 gk3-android.conf 能不能启动 Android：条目是正文、它指的第一级是随带的那一份（第二级在 boot_x 里） ── */

static int entry_and_stage1_ok(const char *root)
{
    return text_is(root, GK3W_ANDROID_ENTRY_REL, gk3w_android_entry) && file_is(root, "EFI/gk3boot/gk3boot.efi", g_bs.s1, g_bs.s1_len);
}

/* 旧布局里经旧外层（systemd-boot）启动 Android 的条目还在：本 machine-id 的直连条目或 gk3boot-android-*（停用的
 * .disabled 不算） */
static int old_entry_cb(void *arg, const char *name, int is_dir)
{
    char direct[64];
    size_t n = strlen(name);
    snprintf(direct, sizeof direct, "%s-android-", MID);
    if (!is_dir && n > 5 && !strcmp(name + n - 5, ".conf") &&
        (!strncmp(name, direct, strlen(direct)) || !strncmp(name, "gk3boot-android-", 16)))
        ++*(int *)arg;
    return 0;
}

static int old_entries_count(const char *root)
{
    tfs t;
    int n = 0;
    tfs_init(&t, root);
    t_list(&t, "loader/entries", old_entry_cb, &n);
    return n;
}

static int old_entries_present(const char *root)
{
    return old_entries_count(root) > 0;
}

/* loader.conf 里我们写的 default 行（esp.h 的 gk3w_loader_conf_edit 的规则）：OURDEF_OLD 旧的 default *-android-<x>.conf
 * 还在；OURDEF_G3 只有清理途中改成的 default gk3-android.conf；OURDEF_NONE 都没有 */
enum { OURDEF_NONE = 0, OURDEF_OLD, OURDEF_G3 };
static int our_default_line(const char *root)
{
    tfs t;
    uint8_t *b = NULL;
    size_t n = 0;
    int r = OURDEF_NONE;
    tfs_init(&t, root);
    if (t_read(&t, "loader/loader.conf", &b, &n, 1u << 20) == 0)
        r = gk3w_loader_conf_edit(b, n, 1, NULL, NULL) ? OURDEF_OLD : gk3w_loader_conf_edit(b, n, 0, NULL, NULL) ? OURDEF_G3 : OURDEF_NONE;
    free(b);
    return r;
}

/* 条目正文里 key 那一行的值（行首可有空白，键与值之间是空白，值去掉首尾空白）；没有返回 0 */
static int entry_value(const uint8_t *c, size_t n, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key), i = 0;
    while (i < n) {
        size_t e = i, s = i, ve;
        while (e < n && c[e] != '\n')
            e++;
        while (s < e && (c[s] == ' ' || c[s] == '\t'))
            s++;
        if (e - s > kl && !memcmp(c + s, key, kl) && (c[s + kl] == ' ' || c[s + kl] == '\t')) {
            for (s += kl; s < e && (c[s] == ' ' || c[s] == '\t'); s++)
                ;
            for (ve = e; ve > s && (c[ve - 1] == ' ' || c[ve - 1] == '\t' || c[ve - 1] == '\r'); ve--)
                ;
            snprintf(out, cap, "%.*s", (int)(ve - s), (const char *)c + s);
            return 1;
        }
        i = e + 1;
    }
    return 0;
}

typedef struct {
    const char *root;
    int n0gk3, versioned, other;    /* sort-key 为 0gk3 的条目数、其中带 version 行的、不是 gk3-android.conf 的 */
} first_ctx;

static int first_cb(void *arg, const char *name, int is_dir)
{
    first_ctx *x = arg;
    char rel[400], v[128];
    tfs t;
    uint8_t *b = NULL;
    size_t n = 0, nl = strlen(name);
    if (is_dir || nl < 6 || strcmp(name + nl - 5, ".conf"))
        return 0;
    snprintf(rel, sizeof rel, "loader/entries/%s", name);
    tfs_init(&t, x->root);
    if (t_read(&t, rel, &b, &n, 1u << 20) == 0 && entry_value(b, n, "sort-key", v, sizeof v) && !strcmp(v, "0gk3")) {
        x->n0gk3++;
        if (entry_value(b, n, "version", v, sizeof v))
            x->versioned++;
        if (strcmp(name, "gk3-android.conf"))
            x->other++;
    }
    free(b);
    return 0;
}

/* 没有 default 行时 systemd-boot 启动的条目经第一级：0gk3 条目里 systemd-boot 排在最前的是 gk3-android.conf（完整的正文、
 * 指着随带的第一级）。systemd-boot 的排法（boot_entry_compare）：sort-key，再按 version 从大到小、带 version 行的排在不带
 * 的前面，最后按 ID。gk3-android.conf 不带 version 行：带 version 行的 0gk3 条目（旧入口条目）一个都不能有；不带的除了它
 * 也不能有别的（不论 ID 的先后） */
static int first_0gk3_ok(const char *root)
{
    first_ctx x = {root, 0, 0, 0};
    tfs t;
    tfs_init(&t, root);
    t_list(&t, "loader/entries", first_cb, &x);
    return x.n0gk3 > 0 && !x.versioned && !x.other && entry_and_stage1_ok(root);
}

/* 摆盘时旧布局的条目数（old_entries_count）：power_cut_ok 据此查 loader.conf 的不变式；-1 不查 */
static int g_old_seeded = -1;

/* 断电的不变式。loader.conf 里我们写的旧 default 行在删任何旧条目之前就已改成 default gk3-android.conf（同 HAL）：它还在
 * 时，旧布局的条目一个都不少（g_old_seeded 为 -1 时不查）。回落路径已是 Visor：旧布局的条目都已删掉，Visor 经
 * gk3-android.conf 能启动随带的第一级。回落路径没变：strict 为 0 时就算成立（安装写 gk3-android.conf 之前的几步：这时旧外层
 * 可以进不了 Android，重新运行安装器即可）；strict 为 1 时（bootmgr 的每一步、安装写好 gk3-android.conf 之后）旧外层还要
 * 经第一级或旧布局启动 Android，按 loader.conf 里的那一行：旧的还在时，旧布局的条目还在，或者 gk3-android.conf 是完整的
 * 正文、它指的是随带的第一级；default gk3-android.conf 时 gk3-android.conf 是正文；都没有时 systemd-boot 取排序最前的
 * 条目，它要是 gk3-android.conf（first_0gk3_ok） */
static int power_cut_ok(const char *root, const uint8_t *fb_before, size_t fb_len, int strict, char *why, size_t cap)
{
    int lc = our_default_line(root);
    if (g_old_seeded >= 0 && lc == OURDEF_OLD && old_entries_count(root) < g_old_seeded) {
        snprintf(why, cap, "an old entry was deleted while loader/loader.conf still has our old default line");
        return 0;
    }
    if (file_is(root, "EFI/BOOT/BOOTAA64.EFI", fb_before, fb_len)) {
        if (!strict || (lc == OURDEF_OLD && (old_entries_present(root) || entry_and_stage1_ok(root))) ||
            (lc == OURDEF_G3 && entry_and_stage1_ok(root)) || (lc == OURDEF_NONE && first_0gk3_ok(root)))
            return 1;
        snprintf(why, cap, "the old boot manager is on the fallback and its default (loader.conf: %s) does not boot Android through "
                 "gk3-android.conf and the first stage or the old layout",
                 lc == OURDEF_OLD ? "old default line" : lc == OURDEF_G3 ? "default gk3-android.conf" : "no default of ours, first 0gk3 entry");
        return 0;
    }
    if (!file_is(root, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len)) {
        snprintf(why, cap, "the fallback is neither the old file nor Visor");
        return 0;
    }
    if (old_entries_present(root)) {
        snprintf(why, cap, "Visor is on the fallback while entries of the old layout are still there");
        return 0;
    }
    if (!text_is(root, GK3W_ANDROID_ENTRY_REL, gk3w_android_entry)) {
        snprintf(why, cap, "Visor is on the fallback but gk3-android.conf is missing or damaged");
        return 0;
    }
    if (!file_is(root, "EFI/gk3boot/gk3boot.efi", g_bs.s1, g_bs.s1_len)) {
        snprintf(why, cap, "Visor is on the fallback but EFI/gk3boot/gk3boot.efi is not the bundled first stage");
        return 0;
    }
    return 1;
}

/* 被测步骤用的文件操作：Linux 上是上面那份 POSIX 实现，Windows 上是 gk3w 自己的（gk3w_wefs）；报错的 code 都记进 t */
#ifdef _WIN32
static gk3w_wefs g_wefs;
static tfs *g_wt;
static int (*g_wfail)(void *ctx, gk3w_touched t, const char *code, const char *rel, const char *human);
static int w_fail(void *ctx, gk3w_touched t, const char *code, const char *rel, const char *human)
{
    snprintf(g_wt->last_code, sizeof g_wt->last_code, "%s", code);
    return g_wfail(ctx, t, code, rel, human);
}
/* 整卷写到介质要管理员权限：测试不以管理员身份运行时打开卷会被拒绝（ERROR_ACCESS_DENIED），这时只走过了找卷的
 * 那一段，记下次数、照常继续；以管理员身份运行时真的写 %TEMP% 所在的卷 */
static int (*g_wflush)(void *ctx);
static int g_flush_done, g_flush_denied;
static int w_flush(void *ctx)
{
    if (!g_wflush(ctx)) {
        g_flush_done++;
        return 0;
    }
    if (g_wefs.err == ERROR_ACCESS_DENIED) {
        g_flush_denied++;
        return 0;
    }
    return -1;
}
#endif

static const gk3w_efs *flow_fs(const char *root, tfs *t)
{
    tfs_init(t, root);
#ifdef _WIN32
    {
        wchar_t w[600];
        MultiByteToWideChar(CP_UTF8, 0, root, -1, w, 600);
        for (wchar_t *p = w; *p; p++)
            if (*p == L'/')
                *p = L'\\';
        gk3w_wefs_init(&g_wefs, w, 1);
        g_wt = t;
        g_wfail = g_wefs.fs.fail;
        g_wefs.fs.fail = w_fail;
        g_wflush = g_wefs.fs.flush;
        g_wefs.fs.flush = w_flush;
        return &g_wefs.fs;
    }
#else
    return &t->fs;
#endif
}

/* ── 记下被测步骤动盘的先后：包在上面那份文件操作外面，写、改名、删除、刷写各记一行 "<操作> <rel>"（读与列目录
 * 不记） ── */

typedef struct {
    gk3w_efs fs;
    const gk3w_efs *in;
} recfs;

static recfs g_rec;
static char g_ops[1024][GK3W_REL_MAX + 16];
static size_t g_nops;

static void rec_op(const char *what, const char *rel)
{
    if (g_nops < sizeof g_ops / sizeof g_ops[0])
        snprintf(g_ops[g_nops++], sizeof g_ops[0], "%s %s", what, rel);
}

#define REC_IN(c) (((recfs *)(c))->in)
static const char *g_read_fails;   /* 非 NULL：读这个文件时出错 */
static int r_read(void *c, const char *rel, uint8_t **d, size_t *n, size_t max)
{
    if (g_read_fails && !strcmp(rel, g_read_fails)) {
        *d = NULL, *n = 0;
        return -1;
    }
    return REC_IN(c)->read(REC_IN(c)->ctx, rel, d, n, max);
}
static const char *g_kind_fails;   /* 非 NULL：查这个文件在不在时出错 */
static int r_kind(void *c, const char *rel)
{
    if (g_kind_fails && !strcmp(rel, g_kind_fails))
        return -1;
    return REC_IN(c)->kind(REC_IN(c)->ctx, rel);
}
static int64_t r_size(void *c, const char *rel)
{
    return REC_IN(c)->size(REC_IN(c)->ctx, rel);
}
static int r_list(void *c, const char *rel, int (*cb)(void *arg, const char *name, int is_dir), void *arg)
{
    return REC_IN(c)->list(REC_IN(c)->ctx, rel, cb, arg);
}
static int r_write(void *c, const char *rel, const uint8_t *d, size_t n)
{
    rec_op("write", rel);
    return REC_IN(c)->write(REC_IN(c)->ctx, rel, d, n);
}
static int r_replace(void *c, const char *rel, const uint8_t *d, size_t n)
{
    rec_op("replace", rel);
    return REC_IN(c)->replace(REC_IN(c)->ctx, rel, d, n);
}
static int r_remove(void *c, const char *rel)
{
    rec_op("remove", rel);
    return REC_IN(c)->remove(REC_IN(c)->ctx, rel);
}
static int r_rmtree(void *c, const char *rel)
{
    rec_op("rmtree", rel);
    return REC_IN(c)->rmtree(REC_IN(c)->ctx, rel);
}
static int g_flush_fails;      /* 1：刷写失败（不往下调） */
static int r_flush(void *c)
{
    rec_op("flush", "");
    return g_flush_fails ? -1 : REC_IN(c)->flush(REC_IN(c)->ctx);
}
static int64_t r_free_kib(void *c)
{
    return REC_IN(c)->free_kib(REC_IN(c)->ctx);
}
static int r_fail(void *c, gk3w_touched t, const char *code, const char *rel, const char *human)
{
    return REC_IN(c)->fail(REC_IN(c)->ctx, t, code, rel, human);
}

/* 包上 in，清空记录 */
static const gk3w_efs *rec_wrap(const gk3w_efs *in)
{
    g_rec.in = in;
    g_rec.fs = (gk3w_efs){.ctx = &g_rec, .read = r_read, .kind = r_kind, .size = r_size, .list = r_list, .write = r_write,
                          .replace = r_replace, .remove = r_remove, .rmtree = r_rmtree,
                          .flush = r_flush, .free_kib = r_free_kib, .fail = r_fail, .log = in->log};
    g_nops = 0;
    return &g_rec.fs;
}

/* 从第 from 条起第一条 "<what> <rel>"（rel 为 NULL：不论 rel）；没有返回 -1 */
static long op_find(const char *what, const char *rel, size_t from)
{
    size_t wl = strlen(what);
    for (size_t i = from; i < g_nops; i++)
        if (!strncmp(g_ops[i], what, wl) && g_ops[i][wl] == ' ' && (!rel || !strcmp(g_ops[i] + wl + 1, rel)))
            return (long)i;
    return -1;
}

/* bootmgr 的输入：读得到 LoaderEntryDefault 时 g_var_known = 1，g_var_default 是它的值（NULL = 不存在）。run_flow 照抄进 e */
static int g_var_known;
static const char *g_var_default;

static void run_flow(const char *root, gk3w_ei_mode mode, int def_win, int fresh, gk3w_ei *e, int *scan_rc, int *run_rc, tfs *t)
{
    const gk3w_efs *fs = rec_wrap(flow_fs(root, t));
    memset(e, 0, sizeof *e);
    e->mode = mode;
    e->bs = &g_bs;
    e->default_windows = def_win;
    e->fresh = fresh;
    e->var_default_known = g_var_known;
    snprintf(e->var_default, sizeof e->var_default, "%s", g_var_default ? g_var_default : "");
    *scan_rc = gk3w_ei_scan(e, fs, GK3W_TOUCHED_NO);
    *run_rc = *scan_rc ? -1 : gk3w_ei_run(e, fs, GK3W_EI_ALL);
}

/* ── 场景 ── */

/* 出厂的双系统盘：ESP 上只有 Windows */
static void seed_windows(const char *r)
{
    put(r, "EFI/Microsoft/Boot/bootmgfw.efi", W, sizeof W);
    put(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W);
    puts_(r, "EFI/gk3test/hello.txt", "hello\n");
}

/* ROM v1.0.0 的 HAL 部署的版本目录名（prebuilt-gk3boot 的 version）：现役的、上一版（gk3prev 用的），以及用户自己的条目
 * 引用的一个 */
#define V_CUR "0.2.0-e5.g7d1c0a3"
#define V_PREV "0.1.9-e5.g52be1f0"
#define V_USER "0.1.8-e5.g3c09f11"

/* 以前的安装器写的直连条目（<mid>-android-<槽>.conf）的正文 */
static void old_direct(char *out, size_t cap, const char *mid, char slot)
{
    snprintf(out, cap,
             "title      crDroid 16.0 (gaokun3) \xe2\x80\x94 slot _%c\nversion    gaokun3-slot-%c\nsort-key   zandroid%c\n"
             "options    androidboot.hardware=gaokun3 androidboot.slot_suffix=_%c\nlinux      /%s/android/slot_%c/Image\n"
             "devicetree /%s/android/slot_%c/gaokun3.dtb\ninitrd     /%s/android/slot_%c/ramdisk.img\n",
             slot, slot, slot, slot, mid, slot, mid, slot, mid, slot);
}

/* ROM v1.0.0 的 HAL 写的 gk3boot-android-<槽>.conf（prev = 1：gk3prev-android-<槽>.conf）的正文 */
static void old_gk3(char *out, size_t cap, int prev, char slot, const char *ver)
{
    snprintf(out, cap,
             "title      %s\nversion    gk3boot-%s\nsort-key   %s\nefi        /EFI/gk3boot/%s/gk3boot.efi\n"
             "options    gk3.observe=0 gk3.hint=%c gk3.dispatch=1\n",
             prev ? "Android (previous loader)" : "Android", ver, prev ? "0gk3prev" : "0gk3", ver, slot);
}

/* ROM v1.0.0 的旧布局（systemd-boot）：以前的安装器写的直连条目与 <machine-id>/android/、救援条目与 <machine-id>/rescue/，
 * HAL 写的 gk3boot-android-*（带启动计数的与 .staged）、gk3prev、gk3boot-tools.conf、版本目录与日志；另有一份用户条目（引用
 * 一个版本目录）、别的 machine-id 的直连条目与 gk3probe 的条目 */
static void seed_old(const char *r)
{
    char p[256], c[640];
    seed_windows(r);
    put(r, "EFI/BOOT/BOOTAA64.EFI", SD, sizeof SD);
    put(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", W, sizeof W);
    put(r, "EFI/systemd/systemd-bootaa64.efi", SD, sizeof SD);
    puts_(r, "loader/loader.conf", "timeout 5\nconsole-mode keep\neditor no\ndefault *-android-a.conf\n");
    for (int s = 0; s < 2; s++) {
        snprintf(p, sizeof p, "loader/entries/%s-android-%c.conf", MID, 'a' + s);
        old_direct(c, sizeof c, MID, (char)('a' + s));
        puts_(r, p, c);
        snprintf(p, sizeof p, "%s/android/slot_%c/Image", MID, 'a' + s);
        puts_(r, p, "kernel");
    }
    snprintf(p, sizeof p, "loader/entries/%s-rescue.conf", MID);
    snprintf(c, sizeof c,
             "title      gaokun3 rescue (slot a kernel)\nlinux      /%s/android/slot_a/Image\ninitrd     /%s/rescue/initrd\n"
             "options    loglevel=3 panic=10 gk3.squash=/gaokun3/rescue.squashfs\n",
             MID, MID);
    puts_(r, p, c);
    snprintf(p, sizeof p, "%s/rescue/initrd", MID);
    puts_(r, p, "rescue");
    snprintf(p, sizeof p, "loader/entries/%s-android-a.conf", OMID);
    old_direct(c, sizeof c, OMID, 'a');
    puts_(r, p, c);
    snprintf(p, sizeof p, "%s/android/slot_a/Image", OMID);
    puts_(r, p, "kernel");
    old_gk3(c, sizeof c, 0, 'a', V_CUR);
    puts_(r, "loader/entries/gk3boot-android-a+2.conf", c);
    old_gk3(c, sizeof c, 0, 'b', V_CUR);
    puts_(r, "loader/entries/gk3boot-android-b.conf", c);
    puts_(r, "loader/entries/gk3boot-android-b.conf.staged", c);
    old_gk3(c, sizeof c, 1, 'a', V_PREV);
    puts_(r, "loader/entries/gk3prev-android-a.conf", c);
    puts_(r, "loader/entries/gk3boot-tools.conf", "title      Android fastboot / boot menu\nversion    gk3boot-" V_CUR
                                                  "\nsort-key   0gk3tools\nefi        /EFI/gk3boot/" V_CUR
                                                  "/gk3boot.efi\noptions    gk3.action=fastboot\n");
    puts_(r, "loader/entries/gk3probe.conf", "title probe\nefi /EFI/gk3boot/probe/gk3probe.efi\n");
    /* 用户自己的条目引用一个版本目录：留着 */
    puts_(r, "loader/entries/arch.conf", "title Arch\nefi /EFI/gk3boot/" V_USER "/gk3boot.efi\n");
    puts_(r, "EFI/gk3boot/" V_CUR "/gk3boot.efi", "old loader");
    puts_(r, "EFI/gk3boot/" V_CUR "/fastboot.img", "old executor");
    puts_(r, "EFI/gk3boot/" V_PREV "/gk3boot.efi", "previous loader");
    puts_(r, "EFI/gk3boot/" V_USER "/gk3boot.efi", "user's");
    puts_(r, "EFI/gk3boot/log/boot-1.txt", "log");
}

static void test_apply_windows(void)
{
    char r[600];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    const char *want[N_NEW + 3];
    fresh_dir(r, sizeof r, "apply-windows");
    seed_windows(r);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0);
    CHECK(e.windows && e.aa_change && e.fb_orig && !e.bc_orig && !e.android && e.foreign == 0);
    CHECK(e.drop_timeout);   /* 原来的回落路径是 Windows 启动管理器：LoaderConfigTimeout 要删 */
    CHECK(new_layout_ok(r, gk3w_boot_conf(1, 0)));
    CHECK(file_is(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", W, sizeof W) && file_is(r, "EFI/Microsoft/Boot/bootmgfw.efi", W, sizeof W));
    for (size_t i = 0; i < N_NEW; i++)
        want[i] = NEW_FILES[i];
    want[N_NEW] = "EFI/BOOT/BOOTAA64.EFI.before-gaokun3";
    want[N_NEW + 1] = "EFI/Microsoft/Boot/bootmgfw.efi";
    want[N_NEW + 2] = "EFI/gk3test/hello.txt";
    CHECK(tree_is(r, want, N_NEW + 3));
    /* 写过的都记下了（Linux 卸下重挂后据此比对）：新布局的 11 个加回落路径的备份 */
    CHECK(e.n_written == N_NEW + 1);
    CHECK(e.need_kib > 256 && e.need_kib < 1024);
    gk3w_ei_free(&e);
    /* 再装一次：什么都不用写 */
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && e.n_written == 0 && !e.aa_change && !e.fb_orig);
    gk3w_ei_free(&e);
    /* 默认 Windows：boot.conf (c) 的正文 */
    run_flow(r, GK3W_EI_APPLY, 1, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && e.n_written == 1 && text_is(r, "EFI/visor/boot.conf", gk3w_boot_conf(1, 1)));
    gk3w_ei_free(&e);
}

static void test_apply_fresh(void)
{
    char r[600];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    fresh_dir(r, sizeof r, "apply-fresh");
    run_flow(r, GK3W_EI_APPLY, 0, 1, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && !e.fb_orig && !e.has_fallback);
    CHECK(new_layout_ok(r, gk3w_boot_conf(0, 0)));
    CHECK(tree_is(r, NEW_FILES, N_NEW));
    gk3w_ei_free(&e);
    /* 整盘清空且保留安装器分区：Visor 那几步先写，其余之后 */
    fresh_dir(r, sizeof r, "apply-fresh-split");
    {
        const gk3w_efs *fs = flow_fs(r, &t);
        memset(&e, 0, sizeof e);
        e.mode = GK3W_EI_APPLY, e.bs = &g_bs, e.fresh = 1;
        CHECK(gk3w_ei_scan(&e, fs, GK3W_TOUCHED_YES) == 0 && gk3w_ei_run(&e, fs, GK3W_EI_VISOR_FIRST) == 0);
    {
        static const char *const first[] = {"EFI/BOOT/BOOTAA64.EFI", "EFI/visor/boot.conf", "EFI/visor/icons/linux.png",
                                            "EFI/visor/icons/windows.png", "EFI/visor/logo.png"};
        CHECK(tree_is(r, first, 5) && text_is(r, "EFI/visor/boot.conf", gk3w_boot_conf(0, 0)));
    }
        CHECK(gk3w_ei_run(&e, fs, GK3W_EI_REST) == 0 && new_layout_ok(r, gk3w_boot_conf(0, 0)) && tree_is(r, NEW_FILES, N_NEW));
    }
    gk3w_ei_free(&e);
}

static void test_apply_old(void)
{
    char r[600];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    fresh_dir(r, sizeof r, "apply-old");
    seed_old(r);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0);
    /* 回落路径上是随带的 systemd-boot：我们的，不另留备份；原来的 Windows 备份不动 */
    CHECK(!e.fb_orig && e.aa_change && e.foreign == 1 && e.android);
    CHECK(e.drop_timeout);   /* 原来是 systemd-boot：它的菜单留下的 LoaderConfigTimeout 要删 */
    CHECK(new_layout_ok(r, gk3w_boot_conf(1, 0)));
    CHECK(file_is(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", W, sizeof W));
    /* loader.conf 只删了我们的 default 行（在删条目之前），EFI/systemd/ 不动 */
    CHECK(text_is(r, "loader/loader.conf", "timeout 5\nconsole-mode keep\neditor no\n"));
    CHECK(op_find("replace", "loader/loader.conf", 0) >= 0 && op_find("replace", "loader/loader.conf", 0) < op_find("remove", NULL, 0));
    CHECK(file_is(r, "EFI/systemd/systemd-bootaa64.efi", SD, sizeof SD));
    /* 用户条目与它引用的版本目录、日志、gk3probe 的条目留着 */
    CHECK(text_is(r, "EFI/gk3boot/" V_USER "/gk3boot.efi", "user's") && text_is(r, "EFI/gk3boot/log/boot-1.txt", "log"));
    /* 两个 machine-id 的直连条目一样对待（linux 行没改过：删），内核与救援系统没有条目再用：连 <machine-id>/ 一起删，
     * 不留空目录 */
    CHECK(!exists_in(r, MID) && !exists_in(r, OMID));
    {
        const char *want[N_NEW + 12];
        size_t n = 0;
        for (size_t i = 0; i < N_NEW; i++)
            want[n++] = NEW_FILES[i];
        want[n++] = "EFI/BOOT/BOOTAA64.EFI.before-gaokun3";
        want[n++] = "EFI/Microsoft/Boot/bootmgfw.efi";
        want[n++] = "EFI/gk3test/hello.txt";
        want[n++] = "EFI/systemd/systemd-bootaa64.efi";
        want[n++] = "loader/loader.conf";
        want[n++] = "loader/entries/arch.conf";
        want[n++] = "loader/entries/gk3probe.conf";
        want[n++] = "EFI/gk3boot/" V_USER "/gk3boot.efi";
        want[n++] = "EFI/gk3boot/log/boot-1.txt";
        CHECK(tree_is(r, want, n));
    }
    gk3w_ei_free(&e);
}

/* HAL 测试（device 树 tests/boot_control/run.sh 的 mfresh）里的那块旧布局 ESP 的 machine-id：HM 的直连条目、救援与 recovery
 * 条目都是以前的安装器写的；MID 的直连条目 linux 行被用户改过；OMID 的直连条目停用过；HM4 的救援条目不是安装器写的（没有
 * gk3.squash=），也没有 HM4/；HM6/ 是别的发行版用 kernel-install 装的 */
#define HM "8a29534fa802480d9fbb71aa18c01d7b"
#define HM4 "00112233445566778899aabbccddeeff"
#define HM6 "ffeeddccbbaa99887766554433221100"
/* 另有本来就空着的 HM7/ */
#define HM7 "77777777777777777777777777777777"

static void seed_hal(const char *r)
{
    char p[256], c[640];
    seed_windows(r);
    put(r, "EFI/BOOT/BOOTAA64.EFI", SD, sizeof SD);
    put(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", W, sizeof W);
    put(r, "EFI/systemd/systemd-bootaa64.efi", SD, sizeof SD);
    puts_(r, "loader/loader.conf", "timeout 5\ndefault *-android-b.conf\n");
    old_gk3(c, sizeof c, 0, 'a', V_CUR);
    puts_(r, "loader/entries/gk3boot-android-a.conf", c);
    puts_(r, "loader/entries/gk3boot-android-a.conf.staged", "efi /EFI/gk3boot/" V_CUR "/gk3boot.efi\n");
    old_gk3(c, sizeof c, 0, 'b', V_CUR);
    puts_(r, "loader/entries/gk3boot-android-b.conf", c);
    old_gk3(c, sizeof c, 1, 'b', V_CUR);
    puts_(r, "loader/entries/gk3prev-android-b.conf", c);
    puts_(r, "loader/entries/gk3boot-tools.conf", "title tools\nefi /EFI/gk3boot/" V_CUR "/gk3boot.efi\noptions gk3.action=fastboot\n");
    puts_(r, "EFI/gk3boot/" V_CUR "/gk3boot.efi", "old loader");
    for (int k = 0; k < 2; k++) {
        old_direct(c, sizeof c, HM, (char)('a' + k));
        snprintf(p, sizeof p, "loader/entries/" HM "-android-%c.conf", 'a' + k);
        puts_(r, p, c);
        snprintf(p, sizeof p, HM "/android/slot_%c/Image", 'a' + k);
        puts_(r, p, "IMG");
    }
    old_direct(c, sizeof c, MID, 'a');
    *strstr(c, "/Image\n") = 0;
    strcat(c, "/Image-custom\n");
    snprintf(p, sizeof p, "loader/entries/%s-android-a.conf", MID);
    puts_(r, p, c);
    snprintf(p, sizeof p, "%s/android/slot_a/Image-custom", MID);
    puts_(r, p, "IMG");
    old_direct(c, sizeof c, OMID, 'b');
    snprintf(p, sizeof p, "loader/entries/%s-android-b.conf.disabled", OMID);
    puts_(r, p, c);
    snprintf(p, sizeof p, "%s/android/slot_b/Image", OMID);
    puts_(r, p, "IMG");
    for (int k = 0; k < 2; k++) {
        snprintf(c, sizeof c,
                 "title      gaokun3 rescue (slot %c kernel)\nlinux      /" HM "/android/slot_%c/Image\ninitrd     /" HM
                 "/rescue/initramfs.img\noptions    loglevel=3 panic=10 gk3.squash=/gaokun3/rescue.squashfs\n",
                 'a' + k, 'a' + k);
        puts_(r, k ? "loader/entries/" HM "-rescue-b.conf" : "loader/entries/" HM "-rescue.conf", c);
    }
    puts_(r, "loader/entries/" HM "-recovery-a.conf",
          "title recovery\nlinux /" HM "/android/slot_a/Image\ninitrd /" HM "/android/slot_a/recovery-ramdisk.img\n");
    puts_(r, HM "/rescue/rescue.squashfs", "SQ");
    puts_(r, "loader/entries/" HM4 "-rescue.conf", "title my rescue\nlinux /" HM4 "/android/slot_a/Image\noptions console=tty0\n");
    puts_(r, HM6 "/6.12.0-1-arm64/linux", "K");
    puts_(r, "loader/entries/" HM6 "-6.12.0-1-arm64.conf", "title Debian\nlinux /" HM6 "/6.12.0-1-arm64/linux\n");
    snprintf(p, sizeof p, "%s/" HM7, r);
    mkdir(p, 0755);
    /* 用户自己的条目引用的一个 ROM v1.0.0 的版本目录 */
    puts_(r, "loader/entries/arch.conf", "title Arch\nefi /EFI/gk3boot/" V_USER "/gk3boot.efi\n");
    puts_(r, "EFI/gk3boot/" V_USER "/gk3boot.efi", "user's");
}

/* 清理旧布局的规则同 ROM 的 HAL 的迁移清理（boot_control 的 MigrationCleanup），每个 machine-id 一样对待：HAL 测试那块
 * ESP 清理之后，留下的条目与 <machine-id>/ 同 HAL 测试的期望（条目只剩 gk3-android.conf 与用户的：linux 行改过的直连条目、
 * 不是安装器写的救援条目、别的发行版的条目；HM/ 与 OMID/ 删掉，MID/ 仍被条目引用、留着，HM6/ 与本来就空着的 HM7/ 不动）。
 * loader.conf 里我们的 default 行同 HAL 删掉。与 HAL 不同的只有：没人引用的 ROM v1.0.0 版本目录另删掉（用户条目引用的
 * 留着）。清理完再跑一次（安装、
 * bootmgr 各一次）什么都不写、不删，ESP 一个字节不变。安装与 bootmgr 各从头一遍 */
static void test_hal_rules(void)
{
    for (int bootmgr = 0; bootmgr < 2; bootmgr++) {
        char r[600], p[2][160];
        gk3w_ei e;
        tfs t;
        int sr, rr;
        uint64_t sum;
        const char *want[N_NEW + 16];
        size_t n = 0;
        fresh_dir(r, sizeof r, "hal-rules");
        seed_hal(r);
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && new_layout_ok(r, gk3w_boot_conf(1, 0)));
        gk3w_ei_free(&e);
        for (size_t i = 0; i < N_NEW; i++)
            want[n++] = NEW_FILES[i];
        want[n++] = "EFI/BOOT/BOOTAA64.EFI.before-gaokun3";
        want[n++] = "EFI/Microsoft/Boot/bootmgfw.efi";
        want[n++] = "EFI/gk3test/hello.txt";
        want[n++] = "EFI/systemd/systemd-bootaa64.efi";
        want[n++] = "loader/loader.conf";
        want[n++] = "loader/entries/" HM4 "-rescue.conf";
        snprintf(p[0], sizeof p[0], "loader/entries/%s-android-a.conf", MID);
        want[n++] = p[0];
        snprintf(p[1], sizeof p[1], "%s/android/slot_a/Image-custom", MID);
        want[n++] = p[1];
        want[n++] = "loader/entries/" HM6 "-6.12.0-1-arm64.conf";
        want[n++] = HM6 "/6.12.0-1-arm64/linux";
        want[n++] = "loader/entries/arch.conf";
        want[n++] = "EFI/gk3boot/" V_USER "/gk3boot.efi";
        CHECK(tree_is(r, want, n));
        CHECK(exists_in(r, HM7));
        CHECK(text_is(r, "loader/loader.conf", "timeout 5\n"));
        /* 重跑：安装、bootmgr 都什么都不写、不删 */
        sum = tree_sum(r, "");
        for (int again = 0; again < 2; again++) {
            run_flow(r, again ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
            if (!(sr == 0 && rr == 0 && e.n_written == 0 && e.n_del == 0 && e.n_rmd == 0 && tree_sum(r, "") == sum &&
                  exists_in(r, HM7))) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: %s after %s changed the ESP: written %zu, deleted %zu + %zu directories\n", __FILE__,
                        __LINE__, again ? "bootmgr" : "apply", bootmgr ? "bootmgr" : "apply", e.n_written, e.n_del, e.n_rmd);
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
        }
    }
}

/* 旧布局本机的内核与救援系统被留下的条目引用（测试工具写的条目借用 ESP 上的 ramdisk，用户自己写的条目）：引用的目录
 * 留着，<machine-id>/ 也留着；没人用的照删。引用的写法可以是反斜杠、连续的斜杠、大小写不同。安装与只换启动管理器各一遍 */
static void test_old_files_user_entry(void)
{
    char r[600], rel[400], conf[400];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    for (int bootmgr = 0; bootmgr < 2; bootmgr++) {
        /* 引用 android/（反斜杠、大写）：android/ 整个留着，rescue/ 删掉 */
        fresh_dir(r, sizeof r, "old-files-android");
        seed_old(r);
        snprintf(rel, sizeof rel, "%s/android/slot_a/ramdisk.img", MID);
        puts_(r, rel, "ramdisk");
        snprintf(conf, sizeof conf, "title ktest x\nlinux /kt-x/Image\ninitrd \\%s\\ANDROID\\slot_a\\ramdisk.img\n", MID);
        puts_(r, "loader/entries/kt-x.conf", conf);
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && text_is(r, "loader/entries/kt-x.conf", conf));
        CHECK(text_is(r, rel, "ramdisk"));
        snprintf(rel, sizeof rel, "%s/android/slot_b/Image", MID);
        CHECK(text_is(r, rel, "kernel"));
        snprintf(rel, sizeof rel, "%s/rescue", MID);
        CHECK(!exists_in(r, rel));
        snprintf(rel, sizeof rel, "loader/entries/%s-android-a.conf", MID);
        CHECK(!exists_in(r, rel));   /* 我们的直连条目照删 */
        gk3w_ei_free(&e);
        /* 只引用 rescue/（连续的斜杠）：rescue/ 留着，android/ 删掉，<machine-id>/ 留着 */
        fresh_dir(r, sizeof r, "old-files-rescue");
        seed_old(r);
        snprintf(conf, sizeof conf, "title my rescue\nlinux //%s//rescue//initrd\n", MID);
        puts_(r, "loader/entries/my-rescue.conf", conf);
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0);
        snprintf(rel, sizeof rel, "%s/rescue/initrd", MID);
        CHECK(text_is(r, rel, "rescue"));
        snprintf(rel, sizeof rel, "%s/android", MID);
        CHECK(!exists_in(r, rel));
        gk3w_ei_free(&e);
        /* <machine-id>/ 里另有别的东西：两个目录删掉，<machine-id>/ 与那个东西留着 */
        fresh_dir(r, sizeof r, "old-files-other");
        seed_old(r);
        snprintf(rel, sizeof rel, "%s/notes.txt", MID);
        puts_(r, rel, "mine");
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && text_is(r, rel, "mine"));
        snprintf(rel, sizeof rel, "%s/android", MID);
        CHECK(!exists_in(r, rel));
        snprintf(rel, sizeof rel, "%s/rescue", MID);
        CHECK(!exists_in(r, rel));
        gk3w_ei_free(&e);
        /* 相对路径与 "/./"：两个目录都留着 */
        fresh_dir(r, sizeof r, "old-files-relative");
        seed_old(r);
        snprintf(conf, sizeof conf, "title rel\nlinux %s/android/slot_a/Image\ninitrd /%s/./rescue/initrd\n", MID, MID);
        puts_(r, "loader/entries/rel.conf", conf);
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0);
        snprintf(rel, sizeof rel, "%s/android/slot_a/Image", MID);
        CHECK(text_is(r, rel, "kernel"));
        snprintf(rel, sizeof rel, "%s/rescue/initrd", MID);
        CHECK(text_is(r, rel, "rescue"));
        gk3w_ei_free(&e);
        /* <machine-id>/ 里有一个叫 rescue 的文件（不是目录）：算别的东西，android/ 删掉，文件与 <machine-id>/ 留着 */
        fresh_dir(r, sizeof r, "old-files-rescue-file");
        seed_old(r);
        snprintf(rel, sizeof rel, "%s/rescue", MID);
        CHECK(exists_in(r, rel));
        {
            char d[600];
            snprintf(d, sizeof d, "%s/%s/rescue", r, MID);
            /* seed_old 建的是目录：换成同名的文件 */
            snprintf(conf, sizeof conf, "%s/initrd", d);
            unlink(conf);
            rmdir(d);
        }
        puts_(r, rel, "a file");
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && text_is(r, rel, "a file"));
        snprintf(rel, sizeof rel, "%s/android", MID);
        CHECK(!exists_in(r, rel));
        gk3w_ei_free(&e);
        /* 本来就空着的 <machine-id>/（可能是别的发行版的条目目录）：不动 */
        fresh_dir(r, sizeof r, "old-files-empty-mid");
        seed_windows(r);
        snprintf(rel, sizeof rel, "%s/%s", r, MID);
        CHECK(mkdir(rel, 0755) == 0);
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && exists_in(r, MID));
        gk3w_ei_free(&e);
    }
}

/* 删掉我们的条目之后还在的条目读不了（大于 1 MiB）：看不出它引用了哪个版本目录，版本目录都留着，读得了之后再删（用户
 * 条目引用的照旧留着）。Live 上文件名带 Latin-1 以外字符的条目列成带 '?' 的名字（主机上直接用这个名字建文件），按这个
 * 名字打开的未必是它自己，同样都留着；两个条目列成同名、经过真实 vfat 查找的一例在 test-live 第 10 节。名字太长、
 * "loader/entries/<名字>" 放不进 GK3W_REL_MAX 的用户条目（241 字节起）同样都留着，也算别的系统的条目：241 个 ASCII 字符
 * （路径会长过 Windows 的 MAX_PATH，只在主机上）、79 个汉字加 .conf（UTF-8 242 字节）、85 个汉字加 .conf（260 字节，
 * 主机上的文件名放不下，只在 Windows 上）。安装与只换启动管理器各一遍 */
static void test_unreadable_user_entry(void)
{
    char r[600], zh79[300], zh85[300], a241[300], rel[400];
    const char *longs[3];
    size_t n_long = 0, k;
    gk3w_ei e;
    tfs t;
    int sr, rr;
    uint8_t *big = malloc((1u << 20) + 1);
    CHECK(big != NULL);
    if (!big)
        return;
    memset(big, '#', (1u << 20) + 1);
    for (k = 0; k < 85 * 3; k += 3)
        memcpy(zh85 + k, "\xe4\xb8\xad", 3);
    memcpy(zh79, zh85, 79 * 3);
    snprintf(zh79 + 79 * 3, sizeof zh79 - 79 * 3, ".conf");
    snprintf(zh85 + 85 * 3, sizeof zh85 - 85 * 3, ".conf");
    memset(a241, 'u', 236);
    snprintf(a241 + 236, sizeof a241 - 236, ".conf");
    CHECK(strlen(zh79) == 242 && strlen(zh85) == 260 && strlen(a241) == 241);
    longs[n_long++] = zh79;
#ifdef _WIN32
    longs[n_long++] = zh85;
#else
    longs[n_long++] = a241;
#endif
    for (int bootmgr = 0; bootmgr < 2; bootmgr++) {
        fresh_dir(r, sizeof r, "unreadable-entry");
        seed_old(r);
        put(r, "loader/entries/huge.conf", big, (1u << 20) + 1);
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && text_is(r, "EFI/gk3boot/" V_CUR "/gk3boot.efi", "old loader") &&
              text_is(r, "EFI/gk3boot/" V_USER "/gk3boot.efi", "user's"));
        snprintf(rel, sizeof rel, "%s/android/slot_a/Image", MID);
        CHECK(text_is(r, rel, "kernel"));
        snprintf(rel, sizeof rel, "%s/rescue/initrd", MID);
        CHECK(text_is(r, rel, "rescue"));
        gk3w_ei_free(&e);
        put(r, "loader/entries/huge.conf", "title huge\n", 11);
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && !exists_in(r, "EFI/gk3boot/" V_CUR) && text_is(r, "EFI/gk3boot/" V_USER "/gk3boot.efi", "user's"));
        CHECK(!exists_in(r, MID));
        gk3w_ei_free(&e);
#ifndef _WIN32
        /* 读得到的内容不引用现役的版本目录：读到的可能是另一个列成同名的条目 */
        fresh_dir(r, sizeof r, "qmark-entry");
        seed_old(r);
        puts_(r, "loader/entries/??.conf", "title Mine\nefi /EFI/gk3boot/" V_USER "/gk3boot.efi\n");
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && text_is(r, "EFI/gk3boot/" V_CUR "/gk3boot.efi", "old loader") &&
              text_is(r, "EFI/gk3boot/" V_USER "/gk3boot.efi", "user's"));
        gk3w_ei_free(&e);
#endif
        for (size_t i = 0; i < n_long; i++) {
            fresh_dir(r, sizeof r, "long-entry");
            seed_old(r);
            snprintf(rel, sizeof rel, "loader/entries/%s", longs[i]);
            put_u8(r, rel, "title Mine\nefi /EFI/gk3boot/" V_CUR "/gk3boot.efi\n");
            run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
            if (!(sr == 0 && rr == 0 && e.foreign == 2 && text_is(r, "EFI/gk3boot/" V_CUR "/gk3boot.efi", "old loader") &&
                  text_is(r, "EFI/gk3boot/" V_USER "/gk3boot.efi", "user's"))) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: %s, a user entry whose name is %u bytes: scan %d run %d foreign %u, " V_CUR " %s\n", __FILE__,
                        __LINE__, bootmgr ? "bootmgr" : "apply", (unsigned)strlen(longs[i]), sr, rr, e.foreign,
                        exists_in(r, "EFI/gk3boot/" V_CUR) ? "kept" : "deleted");
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
            unput_u8(r, rel);
        }
    }
    free(big);
}

/* 回落路径上是用户的发行版装的 systemd-boot、ESP 上有它的 UKI：换上 Visor 之前留成 .before-gaokun3；
 * 用户自己的 boot.conf 也留一份 */
static void test_apply_user_sdboot(void)
{
    char r[600];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    fresh_dir(r, sizeof r, "apply-user-sd");
    put(r, "EFI/BOOT/BOOTAA64.EFI", SD2, sizeof SD2);
    puts_(r, "EFI/Linux/arch-linux.efi", "uki");
    puts_(r, "EFI/visor/boot.conf", "timeout=3\n");
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && e.foreign == 1 && !e.windows && e.fb_orig && e.bc_orig);
    CHECK(file_is(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", SD2, sizeof SD2));
    CHECK(text_is(r, "EFI/visor/boot.conf.before-gaokun3", "timeout=3\n"));
    CHECK(new_layout_ok(r, gk3w_boot_conf(1, 0)));
    gk3w_ei_free(&e);
    /* 重跑：boot.conf 已是我们的，备份不再动 */
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && !e.bc_orig && !e.fb_orig && e.n_written == 0);
    CHECK(text_is(r, "EFI/visor/boot.conf.before-gaokun3", "timeout=3\n"));
    gk3w_ei_free(&e);
    /* 用户改过的 boot.conf、而备份已经有了：照写我们的，备份不覆盖 */
    puts_(r, "EFI/visor/boot.conf", "timeout=9\n");
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && !e.bc_orig && text_is(r, "EFI/visor/boot.conf.before-gaokun3", "timeout=3\n"));
    CHECK(text_is(r, "EFI/visor/boot.conf", gk3w_boot_conf(1, 0)));
    gk3w_ei_free(&e);
    /* 回落路径与已有的备份是两份不同的别的引导程序：拒绝，什么都不写 */
    fresh_dir(r, sizeof r, "apply-conflict");
    put(r, "EFI/BOOT/BOOTAA64.EFI", G, sizeof G);
    put(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", SD2, 7);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == -1 && !strcmp(t.last_code, "fallback-conflict"));
    {
        static const char *const want[] = {"EFI/BOOT/BOOTAA64.EFI", "EFI/BOOT/BOOTAA64.EFI.before-gaokun3"};
        CHECK(tree_is(r, want, 2));
    }
    gk3w_ei_free(&e);
}

/* boot.conf 是我们没写完的（空文件、我们正文的前缀：以前原地截断写入时断电留下的）：不当成用户的原件留
 * .before-gaokun3，照写完整的正文。条目与 boot.conf 都写 .tmp 再改名，不再原地截断写入 */
static void test_partial_boot_conf(void)
{
    static const int cut[] = {0, 1, 40};
    char r[600], part[160];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    for (size_t i = 0; i < sizeof cut / sizeof cut[0]; i++) {
        fresh_dir(r, sizeof r, "partial-conf");
        seed_windows(r);
        snprintf(part, sizeof part, "%.*s", cut[i], gk3w_boot_conf(1, 0));
        puts_(r, GK3W_BOOT_CONF_REL, part);
        run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && !e.bc_orig);
        CHECK(text_is(r, "EFI/visor/boot.conf.before-gaokun3", NULL) && new_layout_ok(r, gk3w_boot_conf(1, 0)));
        CHECK(op_find("replace", GK3W_BOOT_CONF_REL, 0) >= 0 && op_find("write", GK3W_BOOT_CONF_REL, 0) < 0);
        CHECK(op_find("replace", GK3W_ANDROID_ENTRY_REL, 0) >= 0 && op_find("write", GK3W_ANDROID_ENTRY_REL, 0) < 0);
        gk3w_ei_free(&e);
    }
    /* 前缀之后又多了别的（用户在我们的正文上改过）：照旧留成 .before-gaokun3 */
    fresh_dir(r, sizeof r, "partial-conf-user");
    seed_windows(r);
    snprintf(part, sizeof part, "%.40sx\n", gk3w_boot_conf(1, 0));
    puts_(r, GK3W_BOOT_CONF_REL, part);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && e.bc_orig && text_is(r, "EFI/visor/boot.conf.before-gaokun3", part));
    CHECK(text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0)));
    gk3w_ei_free(&e);
}

/* ROM v1.0.0 的盘经 OTA 升级到新 ROM 之后：postinstall 写好第一级（ROM 带的那一份，与安装器随带的不是同一个构建）与
 * gk3-android.conf，HAL 的迁移清理删掉了旧条目、<machine-id>/ 与 loader.conf 里我们的 default 行；EFI/gk3boot/ 下 HAL 不碰，
 * 版本目录、日志、gk3probe 的目录与写文件时的临时名都还在。回落路径仍是随带的 systemd-boot */
static void seed_ota(const char *r)
{
    seed_windows(r);
    put(r, "EFI/BOOT/BOOTAA64.EFI", SD, sizeof SD);
    put(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", W, sizeof W);
    put(r, "EFI/systemd/systemd-bootaa64.efi", SD, sizeof SD);
    puts_(r, "loader/loader.conf", "timeout 5\nconsole-mode keep\neditor no\n");
    puts_(r, GK3W_ANDROID_ENTRY_REL, gk3w_android_entry);
    puts_(r, "EFI/gk3boot/gk3boot.efi", "MZ gk3boot-stage1 0.5.0-rom s1abi=2");
    puts_(r, "EFI/gk3boot/" V_CUR "/gk3boot.efi", "old loader");
    puts_(r, "EFI/gk3boot/" V_CUR "/fastboot.img", "old executor");
    puts_(r, "EFI/gk3boot/" V_PREV "/gk3boot.efi", "previous loader");
    puts_(r, "EFI/gk3boot/log/boot-0.txt", "log");
    puts_(r, "EFI/gk3boot/Probe/probe.txt", "probe");
    puts_(r, "EFI/gk3boot/0.2.1-e5.g0a1b2c3.new/gk3boot.efi", "half-written");
}

/* 清理旧布局时 loader.conf 里我们写的 default 行（同 HAL 的 EditDefaultLine）：删任何条目之前改成 default gk3-android.conf、
 * 写到介质，条目都删完、写到介质之后再删掉它；其余字节一个不变（CRLF、注释掉的 default 行、用户自己的 default 行、没有
 * 结尾的换行）；只有这一行时留下空文件；上一次中断时已改成的 default gk3-android.conf 同样删掉；用户自己的 default 行不动、
 * 不写；再跑一次什么都不写；读不了 loader.conf 时一个字节都不动。安装与 bootmgr 各一遍 */
static void test_loader_conf_strip(void)
{
    static const char crlf[] = "timeout 5\r\n# default *-android-a.conf\r\ndefault arch.conf\r\n  default *-android-b.conf \r\neditor no";
    static const char crlf_mid[] = "timeout 5\r\n# default *-android-a.conf\r\ndefault arch.conf\r\n  default gk3-android.conf \r\neditor no";
    static const char crlf_want[] = "timeout 5\r\n# default *-android-a.conf\r\ndefault arch.conf\r\neditor no";
    static const char user[] = "timeout 5\ndefault my-android-a.conf\n#default *-android-a.conf\n";
    for (int boot = 0; boot < 2; boot++) {
        const gk3w_ei_mode mode = boot ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY;
        char r[600];
        gk3w_ei e;
        tfs t;
        int sr, rr;
        long rp, rp2, rm, last_rm = -1;
        uint64_t sum;
        fresh_dir(r, sizeof r, "loader-conf");
        seed_old(r);
        puts_(r, "loader/loader.conf", crlf);
        run_flow(r, mode, 0, 0, &e, &sr, &rr, &t);
        rp = op_find("replace", "loader/loader.conf", 0);
        rp2 = rp < 0 ? -1 : op_find("replace", "loader/loader.conf", (size_t)rp + 1);
        rm = op_find("remove", NULL, 0);
        for (size_t i = 0; i < g_nops; i++)
            if (!strncmp(g_ops[i], "remove ", 7) || !strncmp(g_ops[i], "rmtree ", 7))
                last_rm = (long)i;
        CHECK(sr == 0 && rr == 0 && new_layout_ok(r, gk3w_boot_conf(1, 0)));
        CHECK(e.lc_mid && e.lc_mid_len == strlen(crlf_mid) && !memcmp(e.lc_mid, crlf_mid, e.lc_mid_len));
        CHECK(text_is(r, "loader/loader.conf", crlf_want));
        /* 改写之后先整个写到介质，再删第一个条目；删掉它在最后一个删除与之后的刷写之后；只写这两次 */
        CHECK(rp >= 0 && op_find("flush", NULL, (size_t)rp) == rp + 1 && rm > rp + 1);
        CHECK(rp2 > last_rm && op_find("flush", NULL, (size_t)last_rm) < rp2 &&
              op_find("replace", "loader/loader.conf", (size_t)rp2 + 1) < 0);
        gk3w_ei_free(&e);
        sum = tree_sum(r, "");
        run_flow(r, mode, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && e.n_written == 0 && !e.lc_mid && !e.lc_end && op_find("replace", "loader/loader.conf", 0) < 0 &&
              tree_sum(r, "") == sum);
        gk3w_ei_free(&e);
        /* 只有我们的一行：留下空文件；上一次中断时已改成 default gk3-android.conf 的同样删掉 */
        for (int mid = 0; mid < 2; mid++) {
            fresh_dir(r, sizeof r, "loader-conf-only");
            seed_old(r);
            puts_(r, "loader/loader.conf", mid ? "default gk3-android.conf\n" : "default *-android-b.conf\r\n");
            run_flow(r, mode, 0, 0, &e, &sr, &rr, &t);
            CHECK(sr == 0 && rr == 0 && (e.lc_mid == NULL) == mid && e.lc_end && text_is(r, "loader/loader.conf", "") &&
                  new_layout_ok(r, gk3w_boot_conf(1, 0)));
            gk3w_ei_free(&e);
        }
        /* 用户自己的 default 行：不动、不写 */
        fresh_dir(r, sizeof r, "loader-conf-user");
        seed_old(r);
        puts_(r, "loader/loader.conf", user);
        run_flow(r, mode, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && !e.lc_mid && !e.lc_end && text_is(r, "loader/loader.conf", user) &&
              op_find("replace", "loader/loader.conf", 0) < 0 && !old_entries_present(r));
        gk3w_ei_free(&e);
        /* 读不了：扫描就停下（esp-unreadable），一个字节都不写 */
        fresh_dir(r, sizeof r, "loader-conf-unreadable");
        seed_old(r);
        g_read_fails = "loader/loader.conf";
        run_flow(r, mode, 0, 0, &e, &sr, &rr, &t);
        g_read_fails = NULL;
        CHECK(sr == -1 && rr == -1 && !strcmp(t.last_code, "esp-unreadable") && g_nops == 0 && our_default_line(r) == OURDEF_OLD &&
              old_entries_present(r));
        gk3w_ei_free(&e);
    }
}

/* bootmgr 与安装：ROM v1.0.0 经 OTA 升级之后的盘换成新布局。版本目录删掉（第一级从 boot_x 加载第二级，不再有程序读它们），
 * 第一级换成随带的这一份，gk3-android.conf 已是正文、不再写；日志、gk3probe 的目录、写文件时的临时名、loader.conf 留着 */
static void test_bootmgr(void)
{
    char r[600];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    for (int bootmgr = 0; bootmgr < 2; bootmgr++) {
        fresh_dir(r, sizeof r, "ota");
        seed_ota(r);
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && e.android && e.aa_change && !e.fb_orig && e.n_rmd == 2 && e.n_del == 0);
        CHECK(new_layout_ok(r, gk3w_boot_conf(1, 0)));
        CHECK(!exists_in(r, "EFI/gk3boot/" V_CUR) && !exists_in(r, "EFI/gk3boot/" V_PREV));
        CHECK(text_is(r, "EFI/gk3boot/log/boot-0.txt", "log") && text_is(r, "EFI/gk3boot/Probe/probe.txt", "probe") &&
              text_is(r, "EFI/gk3boot/0.2.1-e5.g0a1b2c3.new/gk3boot.efi", "half-written"));
        CHECK(text_is(r, "loader/loader.conf", "timeout 5\nconsole-mode keep\neditor no\n"));
        CHECK(op_find("replace", "EFI/gk3boot/gk3boot.efi", 0) >= 0 && op_find("replace", GK3W_ANDROID_ENTRY_REL, 0) < 0);
        gk3w_ei_free(&e);
        /* 再跑一次：什么都不写、不删 */
        run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && e.n_written == 0 && !e.n_del && !e.n_rmd);
        gk3w_ei_free(&e);
    }
    /* ROM v1.0.0 的旧布局：清理同安装（用户条目引用的版本目录留着），loader.conf 只删我们的 default 行；再跑一次什么都不写 */
    fresh_dir(r, sizeof r, "bootmgr-v100");
    seed_old(r);
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0);
    CHECK(new_layout_ok(r, gk3w_boot_conf(1, 0)));
    CHECK(!exists_in(r, "EFI/gk3boot/" V_CUR) && !exists_in(r, "EFI/gk3boot/" V_PREV) &&
          text_is(r, "EFI/gk3boot/" V_USER "/gk3boot.efi", "user's"));
    CHECK(text_is(r, "loader/loader.conf", "timeout 5\nconsole-mode keep\neditor no\n"));
    gk3w_ei_free(&e);
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && e.n_written == 0 && !e.n_del && !e.n_rmd);
    gk3w_ei_free(&e);
    /* ESP 上的第一级更新（OTA 的 postinstall 写的，第一级 ABI 3）：bootmgr 不换（扫描就停下，报 bootimg-newer-gk3boot，一个
     * 字节都不写）；ABI 更小的、不是 PE 的照换。安装照换：它把同一个 boot.img 写进两槽 */
    {
        static const struct {
            const char *s1;
            int newer;
        } c[] = {
            {"MZ gk3boot-stage1 0.6.0-rom s1abi=3", 1},
            {"MZ xx gk3boot-stage1 0.6.0-rom s1abi=12\0yy", 1},
            {"MZ gk3boot-stage1 0.3.0 s1abi=1", 0},
            {"MZ gk3boot-stage1 0.6.0-rom s1abi=3x", 0},
            {"gk3boot-stage1 0.6.0-rom s1abi=3", 0},
        };
        for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
            fresh_dir(r, sizeof r, "bootmgr-newer-stage1");
            seed_ota(r);
            puts_(r, "EFI/gk3boot/gk3boot.efi", c[i].s1);
            run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
            if (c[i].newer ? !(sr == -1 && !strcmp(t.last_code, "bootimg-newer-gk3boot") && g_nops == 0 &&
                               text_is(r, "EFI/gk3boot/gk3boot.efi", c[i].s1))
                           : !(sr == 0 && rr == 0 && new_layout_ok(r, gk3w_boot_conf(1, 0)))) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: bootmgr over first stage case %zu: scan %d run %d code '%s'\n", __FILE__, __LINE__, i,
                        sr, rr, t.last_code);
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
        }
        fresh_dir(r, sizeof r, "apply-newer-stage1");
        seed_ota(r);
        puts_(r, "EFI/gk3boot/gk3boot.efi", c[0].s1);
        run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && new_layout_ok(r, gk3w_boot_conf(1, 0)));
        gk3w_ei_free(&e);
    }
    /* 新布局上的第一级是用户改过的（或别的构建）、gk3-android.conf 也改过：换成随带的与正文 */
    fresh_dir(r, sizeof r, "bootmgr-new");
    seed_windows(r);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    puts_(r, "EFI/gk3boot/gk3boot.efi", "another first stage");
    puts_(r, GK3W_ANDROID_ENTRY_REL, "title      Android (edited by the user)\n");
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && e.n_written == 2 && new_layout_ok(r, gk3w_boot_conf(1, 0)));
    gk3w_ei_free(&e);
}

/* ASCII（与 Latin-1）串转成 UTF-16LE，bom：前面加 FF FE。返回字节数 */
static size_t utf16le(const char *s, int bom, uint8_t *out)
{
    size_t n = 0;
    if (bom)
        out[n++] = 0xFF, out[n++] = 0xFE;
    for (; *s; s++)
        out[n++] = (uint8_t)*s, out[n++] = 0;
    return n;
}

/* boot.conf 的格式：四行，default= 可以是任何条目 ID；我们的、没写完的、用户的各怎么认；default= 的读法 */
static void test_boot_conf_format(void)
{
    char buf[256], id[GK3W_ID_MAX + 1], v[256], big[80];
    int ab = -1;
    static const char head[] = "# gaokun3: written once by the installer; Android does not change this file.\nselfheal=0\n";
    /* 安装用的三种正文就是这个格式 */
    CHECK(gk3w_boot_conf_parse((const uint8_t *)gk3w_boot_conf(1, 0), strlen(gk3w_boot_conf(1, 0)), &ab, id) && ab == 0 &&
          !strcmp(id, GK3W_ID_ANDROID));
    CHECK(gk3w_boot_conf_parse((const uint8_t *)gk3w_boot_conf(0, 0), strlen(gk3w_boot_conf(0, 0)), &ab, id) && ab == 1 &&
          !strcmp(id, GK3W_ID_ANDROID));
    CHECK(gk3w_boot_conf_parse((const uint8_t *)gk3w_boot_conf(1, 1), strlen(gk3w_boot_conf(1, 1)), &ab, id) && ab == 0 &&
          !strcmp(id, GK3W_ID_WINDOWS));
    CHECK(gk3w_boot_conf_make(buf, sizeof buf, 0, GK3W_ID_WINDOWS) == (int)strlen(gk3w_boot_conf(1, 1)) &&
          !strcmp(buf, gk3w_boot_conf(1, 1)));
    /* 任何条目 ID */
    CHECK(gk3w_boot_conf_make(buf, sizeof buf, 0, "arch") > 0 && gk3w_is_our_boot_conf((const uint8_t *)buf, strlen(buf)) &&
          gk3w_boot_conf_parse((const uint8_t *)buf, strlen(buf), &ab, id) && ab == 0 && !strcmp(id, "arch"));
    CHECK(gk3w_boot_conf_id_ok("Fedora-39.x86_64+3") && gk3w_boot_conf_id_ok("a@b~c") && gk3w_boot_conf_id_ok("7z"));
    CHECK(!gk3w_boot_conf_id_ok("") && !gk3w_boot_conf_id_ok("12") && !gk3w_boot_conf_id_ok("a b") && !gk3w_boot_conf_id_ok("x#y") &&
          !gk3w_boot_conf_id_ok("arch*") && !gk3w_boot_conf_id_ok("\xe4\xb8\xad"));
    memset(big, 'a', 64);
    big[64] = 0;
    CHECK(gk3w_boot_conf_id_ok(big) && gk3w_boot_conf_make(buf, sizeof buf, 1, big) > 0 && gk3w_is_our_boot_conf((const uint8_t *)buf, strlen(buf)));
    big[64] = 'a', big[65] = 0;
    CHECK(!gk3w_boot_conf_id_ok(big) && gk3w_boot_conf_make(buf, sizeof buf, 1, big) == -1);
    CHECK(gk3w_boot_conf_make(buf, 20, 0, "arch") == -1);   /* 放不下 */
    /* 不是我们的：多一个字节、CRLF、多一行、纯数字的 default、autoboot=2、default= 后面是空的、标题不同 */
    {
        static const char *const not_ours[] = {
            "autoboot=0\ndefault=arch\n\n", "autoboot=0\r\ndefault=arch\n", "autoboot=0\ndefault=arch\ntimeout=3\n",
            "autoboot=0\ndefault=2\n", "autoboot=0\ndefault=2", "autoboot=2\ndefault=arch\n", "autoboot=0\ndefault=\n", "autoboot=0\ndefault=",
        };
        for (size_t i = 0; i < sizeof not_ours / sizeof not_ours[0]; i++) {
            snprintf(buf, sizeof buf, "%s%s", head, not_ours[i]);
            CHECK(!gk3w_is_our_boot_conf((const uint8_t *)buf, strlen(buf)));
        }
        CHECK(!gk3w_is_our_boot_conf((const uint8_t *)"# gaokun3\nselfheal=0\nautoboot=0\ndefault=arch\n", 41));
    }
    /* 只缺结尾的 LF（用户在记事本里改过之类）：照样是我们的格式，default= 照读 */
    snprintf(buf, sizeof buf, "%sautoboot=0\ndefault=arch", head);
    CHECK(gk3w_boot_conf_parse((const uint8_t *)buf, strlen(buf), &ab, id) && ab == 0 && !strcmp(id, "arch") &&
          !gk3w_is_partial_boot_conf((const uint8_t *)buf, strlen(buf)));
    /* 没写完的：空文件、固定开头的每一种前缀、default= 之后 gk3-android 与 windows-boot-manager 的每一种严格前缀（以前的
     * 开发版本就地写入时断电留下的）；ID 完整、只缺结尾 LF 的不算 */
    for (int w = 0; w < 2; w++) {
        const char *full = w ? GK3W_ID_WINDOWS : GK3W_ID_ANDROID;
        size_t n;
        gk3w_boot_conf_make(buf, sizeof buf, 0, full);
        for (n = 0; n < strlen(buf) - 1; n++)
            if (!gk3w_is_partial_boot_conf((const uint8_t *)buf, n))
                break;
        if (n < strlen(buf) - 1) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: a %zu-byte prefix of our boot.conf (%s) is not seen as unfinished\n", __FILE__, __LINE__, n, full);
        } else {
            g_run++;
        }
        CHECK(!gk3w_is_partial_boot_conf((const uint8_t *)buf, strlen(buf) - 1) && gk3w_is_our_boot_conf((const uint8_t *)buf, strlen(buf) - 1));
        CHECK(!gk3w_is_partial_boot_conf((const uint8_t *)buf, strlen(buf)));
    }
    /* default= 之后是别的 ID（或只有数字）、没有结尾 LF：不是那两个的前缀，不算没写完 */
    snprintf(buf, sizeof buf, "%sautoboot=0\ndefault=arc", head);
    CHECK(!gk3w_is_partial_boot_conf((const uint8_t *)buf, strlen(buf)) && gk3w_is_our_boot_conf((const uint8_t *)buf, strlen(buf)));
    snprintf(buf, sizeof buf, "%sautoboot=0\ndefault=12", head);
    CHECK(!gk3w_is_partial_boot_conf((const uint8_t *)buf, strlen(buf)) && !gk3w_is_our_boot_conf((const uint8_t *)buf, strlen(buf)));
    snprintf(buf, sizeof buf, "%sautoboot=0\ndefault=gk3-and", head);
    CHECK(gk3w_is_partial_boot_conf((const uint8_t *)buf, strlen(buf)));
    snprintf(buf, sizeof buf, "%sautoboot=0\ndefault=ar ch", head);
    CHECK(!gk3w_is_partial_boot_conf((const uint8_t *)buf, strlen(buf)));
    snprintf(buf, sizeof buf, "%sautoboot=0\ndefault=arch\nx", head);
    CHECK(!gk3w_is_partial_boot_conf((const uint8_t *)buf, strlen(buf)));
    CHECK(!gk3w_is_partial_boot_conf((const uint8_t *)"timeout=3\n", 10) && !gk3w_is_partial_boot_conf((const uint8_t *)"#x", 2) &&
          gk3w_is_partial_boot_conf((const uint8_t *)"# gaok", 6));
    /* 任何一份 boot.conf 里的 default=（Visor 的读法） */
    {
        static const struct {
            const char *text, *want;
        } d[] = {
            {"timeout=3\ndefault=arch\n", "arch"},
            {"  default = \"fedora\"   # the usual one\r\n", "fedora"},
            {"default=arch\ndefault=ubuntu\n", "ubuntu"},
            {"default=arch\ndefault=2\n", NULL},   /* 后出现的算数：序号 */
            {"# default=arch\n", NULL},
            {"default=x y\n", NULL},
            {"default=#1\n", NULL},
            {"defaults=arch\n", NULL},
            {"default=arch#x\n", NULL},
            {"windows {\n}\ndefault=gk3-android\n", "gk3-android"},
        };
        for (size_t i = 0; i < sizeof d / sizeof d[0]; i++) {
            int got = gk3w_boot_conf_default((const uint8_t *)d[i].text, strlen(d[i].text), id);
            if (d[i].want ? !(got && !strcmp(id, d[i].want)) : got) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: default= of boot.conf case %zu\n", __FILE__, __LINE__, i);
            } else {
                g_run++;
            }
        }
    }
    /* 同上，Visor 读文件的那几样：UTF-8 的 BOM、UTF-16LE（带不带 BOM；Windows PowerShell 5.1 的 > 写的就是带 BOM、CRLF 的
     * UTF-16LE）、读到第一个 NUL 为止、行在第一个 CR 处截断、包住整行或键的双引号 */
    {
        static const struct {
            const char *text;
            int enc;   /* 0 原样（按 strlen，NUL 处另给长度）；1 UTF-16LE 带 BOM；2 UTF-16LE 不带 BOM */
            size_t len;
            const char *want;
        } d[] = {
            {"\xEF\xBB\xBF" "default=arch\nselfheal=0\n", 0, 0, "arch"},
            {"default=arch\r\nselfheal=0\r\n", 1, 0, "arch"},
            {"default=arch\r\nselfheal=0\r\n", 2, 0, "arch"},
            {"timeout=3\ndefault=caf\xe9\n", 1, 0, NULL},   /* é 不是条目 ID 的字符 */
            {"default=caf\xc3\xa9\n", 0, 0, NULL},
            {"\"default=arch\"\n", 0, 0, "arch"},
            {"\"default\"=arch\n", 0, 0, "arch"},
            {"default=arch\rx\n", 0, 0, "arch"},
            {"default=arch\n\"default=fedora\"\n", 0, 0, "fedora"},
            {"default=arch\n\0\ndefault=fedora\n", 0, 30, "arch"},
            {"\xEF\xBB" "default=arch\n", 0, 0, NULL},   /* 不完整的 BOM：第一行的键不是 default */
        };
        for (size_t i = 0; i < sizeof d / sizeof d[0]; i++) {
            uint8_t raw[256];
            size_t rl;
            int got;
            if (d[i].enc) {
                rl = utf16le(d[i].text, d[i].enc == 1, raw);
            } else {
                rl = d[i].len ? d[i].len : strlen(d[i].text);
                memcpy(raw, d[i].text, rl);
            }
            got = gk3w_boot_conf_default(raw, rl, id);
            if (d[i].want ? !(got && !strcmp(id, d[i].want)) : got) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: default= of boot.conf (Visor's file reading) case %zu: %d '%s'\n", __FILE__, __LINE__, i, got,
                        got ? id : "");
            } else {
                g_run++;
            }
        }
    }
    /* loader.conf 里的 default（systemd-boot 的读法） */
    CHECK(gk3w_loader_conf_default((const uint8_t *)"timeout 5\ndefault auto-windows\n", 31, v, sizeof v) && !strcmp(v, "auto-windows"));
    CHECK(gk3w_loader_conf_default((const uint8_t *)"default  \"arch.conf\" \n", 21, v, sizeof v) && !strcmp(v, "arch.conf"));
    CHECK(gk3w_loader_conf_default((const uint8_t *)"default a\n  default *-android-b.conf\n", 37, v, sizeof v) && !strcmp(v, "*-android-b.conf"));
    CHECK(!gk3w_loader_conf_default((const uint8_t *)"# default x\ndefaults y\n", 23, v, sizeof v));
    /* 单引号；只有键的行、@ 开头（@saved 以外）的值不算，之前的值照旧；CR 也分行；读到第一个 NUL 为止；引号不成对的照原样；
     * 空值 */
    {
        static const struct {
            const char *text;
            size_t len;
            const char *want;
        } l[] = {
            {"default 'arch.conf'\n", 0, "arch.conf"},
            {"default arch.conf\ndefault\n", 0, "arch.conf"},
            {"default arch.conf\n  default \t \n", 0, "arch.conf"},
            {"default arch.conf\ndefault @foo\n", 0, "arch.conf"},
            {"default arch.conf\ndefault \"@foo\"\n", 0, "arch.conf"},
            {"default arch.conf\ndefault @SAVED\n", 0, "@SAVED"},
            {"default arch.conf\rdefault fedora.conf\n", 0, "fedora.conf"},
            {"default arch.conf\r\ndefault fedora.conf\r\n", 0, "fedora.conf"},
            {"default arch.conf\n\0\ndefault fedora.conf\n", 40, "arch.conf"},
            {"default \"arch.conf'\n", 0, "\"arch.conf'"},
            {"default arch.conf\ndefault ''\n", 0, NULL},
            {"default arch.conf\ndefault \"\n", 0, NULL},
            {"Default arch.conf\n", 0, NULL},
        };
        for (size_t i = 0; i < sizeof l / sizeof l[0]; i++) {
            int got = gk3w_loader_conf_default((const uint8_t *)l[i].text, l[i].len ? l[i].len : strlen(l[i].text), v, sizeof v);
            if (l[i].want ? !(got && !strcmp(v, l[i].want)) : got) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: default of loader.conf case %zu: %d '%s'\n", __FILE__, __LINE__, i, got, got ? v : "");
            } else {
                g_run++;
            }
        }
    }
    CHECK(!gk3w_loader_conf_default(NULL, 0, v, sizeof v) && !gk3w_boot_conf_default(NULL, 0, id));
    /* 清理时 loader.conf 里我们的 default 行（同 HAL 的 EditDefaultLine）：按 LF 分行，去掉首尾空白之后看整行。retarget：
     * default *-android-<x>.conf 换成 default gk3-android.conf，行首行尾的空白与换行原样；不是 retarget：这两种行整行删掉
     * （连同它的 LF / CRLF）。其余字节不动 */
    {
        static const struct {
            int retarget;
            const char *in;
            size_t len;
            const char *want;           /* NULL = 原样 */
            size_t want_len, count;
        } l[] = {
            {0, "timeout 5\ndefault *-android-a.conf\n", 0, "timeout 5\n", 0, 1},
            {0, "timeout 5\r\ndefault *-android-b.conf\r\neditor no\r\n", 0, "timeout 5\r\neditor no\r\n", 0, 1},
            {0, "  default *-android-a.conf \t\r\n", 0, "", 0, 1},
            {0, "\v\fdefault *-android-b.conf\v\n", 0, "", 0, 1},
            {0, "timeout 5\ndefault *-android-a.conf", 0, "timeout 5\n", 0, 1},
            {0, "default *-android-a.conf\ndefault *-android-b.conf\ndefault *-android-a.conf\n", 0, "", 0, 3},
            {0, "default arch.conf\ndefault *-android-b.conf\n", 0, "default arch.conf\n", 0, 1},
            {0, "timeout 5\ndefault gk3-android.conf\n", 0, "timeout 5\n", 0, 1},
            {0, "  default gk3-android.conf \r\neditor no", 0, "editor no", 0, 1},
            {0, "default gk3-android.conf\ndefault *-android-a.conf\n", 0, "", 0, 2},
            {1, "timeout 5\ndefault *-android-a.conf\n", 0, "timeout 5\ndefault gk3-android.conf\n", 0, 1},
            {1, "timeout 5\r\n  default *-android-b.conf \t\r\neditor no", 0, "timeout 5\r\n  default gk3-android.conf \t\r\neditor no", 0, 1},
            {1, "default *-android-a.conf", 0, "default gk3-android.conf", 0, 1},
            {1, "default arch.conf\ndefault *-android-b.conf\ndefault *-android-a.conf\n", 0,
             "default arch.conf\ndefault gk3-android.conf\ndefault gk3-android.conf\n", 0, 2},
            /* 上一次中断时已改成的：retarget 不再改 */
            {1, "timeout 5\ndefault gk3-android.conf\n", 0, NULL, 0, 0},
            /* 不是我们的那一行：注释掉的、用户自己的、写法不同的、只以 CR 分开的（HAL 只按 LF 分行）、NBSP */
            {0, "#default *-android-a.conf\n# default gk3-android.conf\n", 0, NULL, 0, 0},
            {1, "#default *-android-a.conf\n# default *-android-b.conf\n", 0, NULL, 0, 0},
            {0, "default my-android-a.conf\ndefault arch.conf\n", 0, NULL, 0, 0},
            {1, "default my-android-a.conf\ndefault arch.conf\n", 0, NULL, 0, 0},
            {0, "default  *-android-a.conf\ndefault\t*-android-a.conf\nDefault *-android-a.conf\n", 0, NULL, 0, 0},
            {1, "default  *-android-a.conf\ndefault\t*-android-a.conf\nDefault *-android-a.conf\n", 0, NULL, 0, 0},
            {0, "default *-android-c.conf\ndefault *-android-a.conf.bak\ndefault *-android-a.conf x\ndefault gk3-android.confx\n", 0, NULL, 0, 0},
            {0, "default *-android-a.conf\rtimeout 5\n", 0, NULL, 0, 0},
            {1, "default *-android-a.conf\rtimeout 5\n", 0, NULL, 0, 0},
            {0, "\xc2\xa0" "default *-android-a.conf\n", 0, NULL, 0, 0},
            {0, "", 0, NULL, 0, 0},
            /* NUL 照样是普通字节 */
            {0, "a\0b\ndefault *-android-a.conf\n", 29, "a\0b\n", 4, 1},
            {1, "a\0b\ndefault *-android-a.conf\n", 29, "a\0b\ndefault gk3-android.conf\n", 29, 1},
        };
        for (size_t i = 0; i < sizeof l / sizeof l[0]; i++) {
            uint8_t out[128];
            size_t n = l[i].len ? l[i].len : strlen(l[i].in), on = 999, cnt = 999, edited;
            const char *want = l[i].want ? l[i].want : l[i].in;
            size_t wl = l[i].want ? (l[i].want_len ? l[i].want_len : strlen(l[i].want)) : n;
            memset(out, 0xEE, sizeof out);
            edited = gk3w_loader_conf_edit((const uint8_t *)l[i].in, n, l[i].retarget, out, &on);
            (void)gk3w_loader_conf_edit((const uint8_t *)l[i].in, n, l[i].retarget, NULL, &cnt);
            if (edited != l[i].count || on != wl || cnt != wl || memcmp(out, want, wl) || out[wl] != 0xEE) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: loader.conf edit case %zu: %zu lines, %zu bytes left\n", __FILE__, __LINE__, i, edited, on);
            } else {
                g_run++;
            }
        }
    }
    /* systemd-boot 的默认项在 Visor 下是哪个条目 */
    {
        static const struct {
            const char *v, *want;
            int k;
        } m[] = {
            {"auto-windows", GK3W_ID_WINDOWS, 1}, {"AUTO-WINDOWS", GK3W_ID_WINDOWS, 1}, {"gk3-windows.conf", GK3W_ID_WINDOWS, 1},
            {"windows-boot-manager", GK3W_ID_WINDOWS, 1}, {"*-android-a.conf", GK3W_ID_ANDROID, 1},
            {"0123456789abcdef0123456789abcdef-android-b.conf", GK3W_ID_ANDROID, 1}, {"gk3boot-android-a+3.conf", GK3W_ID_ANDROID, 1},
            {"gk3prev-android-b.conf", GK3W_ID_ANDROID, 1}, {"gk3-android.conf", GK3W_ID_ANDROID, 1}, {"gk3-android", GK3W_ID_ANDROID, 1},
            {"arch.conf", "arch", 2}, {"Arch.CONF", "Arch", 2}, {"fedora", "fedora", 2}, {"auto-efi-shell", "auto-efi-shell", 2},
            {"arch*", "", 0}, {"12.conf", "", 0}, {"a b.conf", "", 0}, {"", "", 0},
        };
        for (size_t i = 0; i < sizeof m / sizeof m[0]; i++) {
            int k = gk3w_default_from_sd(m[i].v, id);
            if (k != m[i].k || strcmp(id, m[i].want)) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: '%s' maps to %d '%s', want %d '%s'\n", __FILE__, __LINE__, m[i].v, k, id, m[i].k, m[i].want);
            } else {
                g_run++;
            }
        }
    }
}

/* bootmgr 的 boot.conf 沿用原来的默认项：boot.conf 里有就沿用（Visor 的 ID）；没有时用读得到的
 * LoaderEntryDefault（之后删掉）或 loader.conf 的 default，换成 Visor 的 ID；Windows 启动管理器不在了就是 Android */
static void test_bootmgr_default(void)
{
    char r[600], want[256];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    /* 每一种：摆盘（seed_old 是 ROM v1.0.0 的旧布局：有 Windows、用户的 arch.conf、loader.conf 默认 *-android-a.conf），
     * 读得到变量与否、变量的值，期望的 default 与菜单、最后删不删 LoaderEntryDefault */
    static const struct {
        const char *what;
        int known;
        const char *var, *loader_conf;   /* loader_conf：NULL 不改 seed_old 的那份，"" 删掉 */
        int no_bootmgfw;
        const char *want;
        int autoboot, drop;
    } c[] = {
        {"old, no variables", 0, NULL, NULL, 0, GK3W_ID_ANDROID, 0, 0},
        {"old, LoaderEntryDefault not set, loader.conf auto-windows", 1, NULL, "timeout 5\ndefault auto-windows\n", 0, GK3W_ID_WINDOWS, 0, 0},
        {"old, LoaderEntryDefault auto-windows", 1, "auto-windows", NULL, 0, GK3W_ID_WINDOWS, 0, 1},
        {"old, LoaderEntryDefault our direct entry", 1, "0123456789abcdef0123456789abcdef-android-b.conf", NULL, 0, GK3W_ID_ANDROID, 0, 1},
        {"old, LoaderEntryDefault arch.conf (user's entry)", 1, "arch.conf", NULL, 0, "arch", 0, 1},
        {"old, LoaderEntryDefault ARCH.conf (case)", 1, "ARCH.conf", NULL, 0, "arch", 0, 1},
        {"old, LoaderEntryDefault of an entry that is gone", 1, "gone.conf", NULL, 0, GK3W_ID_ANDROID, 0, 1},
        /* 变量所指的条目已删除：systemd-boot 匹配不到，接着用 loader.conf 的 default；变量照样删掉 */
        {"old, LoaderEntryDefault of a gone entry, loader.conf auto-windows", 1, "gone.conf", "timeout 5\ndefault auto-windows\n", 0,
         GK3W_ID_WINDOWS, 0, 1},
        {"old, LoaderEntryDefault 'gone' (Visor's form), loader.conf auto-windows", 1, "gone", "timeout 5\ndefault auto-windows\n", 0,
         GK3W_ID_WINDOWS, 0, 1},
        {"old, LoaderEntryDefault of a gone entry, loader.conf arch.conf", 1, "Fedora.conf", "default arch.conf\n", 0, "arch", 0, 1},
        {"old, LoaderEntryDefault of a gone entry, no loader.conf", 1, "gone.conf", "", 0, GK3W_ID_ANDROID, 0, 1},
        {"old, LoaderEntryDefault of an entry cleanup deletes", 1, "gk3prev-android-a.conf", NULL, 0, GK3W_ID_ANDROID, 0, 1},
        {"old, LoaderEntryDefault auto-efi-shell", 1, "auto-efi-shell", NULL, 0, GK3W_ID_ANDROID, 0, 1},
        {"old, variables unreadable, loader.conf arch.conf", 0, NULL, "default arch.conf\n", 0, "arch", 0, 0},
        {"old, variables unreadable, no loader.conf", 0, NULL, "", 0, GK3W_ID_ANDROID, 0, 0},
        /* loader.conf 的读法同 systemd-boot：单引号、只有键的 default 行、@ 开头的值 */
        {"old, variables unreadable, loader.conf 'auto-windows'", 0, NULL, "timeout 5\ndefault 'auto-windows'\n", 0, GK3W_ID_WINDOWS, 0, 0},
        {"old, variables unreadable, loader.conf auto-windows and a bare default", 0, NULL, "default auto-windows\ndefault\n", 0,
         GK3W_ID_WINDOWS, 0, 0},
        {"old, variables unreadable, loader.conf auto-windows and default @foo", 0, NULL, "default auto-windows\ndefault @foo\n", 0,
         GK3W_ID_WINDOWS, 0, 0},
        {"old, Windows default but bootmgfw.efi gone", 1, "auto-windows", NULL, 1, GK3W_ID_ANDROID, 0, 1},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        fresh_dir(r, sizeof r, "bootmgr-default");
        seed_old(r);
        if (c[i].loader_conf && !c[i].loader_conf[0]) {
            char p[700];
            snprintf(p, sizeof p, "%s/loader/loader.conf", r);
            unlink(p);
        } else if (c[i].loader_conf) {
            puts_(r, "loader/loader.conf", c[i].loader_conf);
        }
        if (c[i].no_bootmgfw) {
            char p[700];
            snprintf(p, sizeof p, "%s/EFI/Microsoft/Boot/bootmgfw.efi", r);
            unlink(p);
        }
        g_var_known = c[i].known, g_var_default = c[i].var;
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        g_var_known = 0, g_var_default = NULL;
        gk3w_boot_conf_make(want, sizeof want, c[i].autoboot, c[i].want);
        if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, c[i].want) && e.drop_var_default == c[i].drop &&
              text_is(r, GK3W_BOOT_CONF_REL, want))) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: bootmgr default, %s: scan %d run %d default '%s' drop %d\n", __FILE__, __LINE__, c[i].what, sr,
                    rr, e.default_id, e.drop_var_default);
        } else {
            g_run++;
        }
        gk3w_ei_free(&e);
    }
    /* LoaderEntryDefault 匹配得到 systemd-boot 的某个条目：带启动计数的 BLS 条目（fedora+3-0.conf 的 ID 是 fedora.conf）、
     * 自动条目、EFI/Linux 下的 UKI、@saved。systemd-boot 用的是它，loader.conf（这里默认 Windows）不看 */
    {
        static const char *const matched[] = {"fedora.conf", "FEDORA.CONF", "auto-efi-shell", "arch-linux.efi", "@saved"};
        for (size_t i = 0; i < sizeof matched / sizeof matched[0]; i++) {
            fresh_dir(r, sizeof r, "bootmgr-default-matched");
            seed_old(r);
            puts_(r, "loader/loader.conf", "timeout 5\ndefault auto-windows\n");
            puts_(r, "loader/entries/fedora+3-0.conf", "title Fedora\n");
            puts_(r, "EFI/Linux/arch-linux.efi", "uki");
            g_var_known = 1, g_var_default = matched[i];
            run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
            g_var_known = 0, g_var_default = NULL;
            if (!(sr == 0 && rr == 0 && strcmp(e.default_id, GK3W_ID_WINDOWS) && e.drop_var_default)) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: LoaderEntryDefault '%s' that systemd-boot matches: default '%s' drop %d\n", __FILE__,
                        __LINE__, matched[i], e.default_id, e.drop_var_default);
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
        }
    }
    /* 原来的默认项是 EFI/Linux 下的 UKI：Visor 下它是名为"文件名去掉 .efi"的条目，ID 经 id_from_name 换成
     * 小写字母、数字与 -。files 是 EFI/Linux 下的文件，用 | 分开；bls 是另放的一个用户条目（loader/entries 下）。
     * 带 profile 的（<文件名>@<profile 的序号或 ID>）是 systemd-boot 列出的条目，它启动的就是这个 profile、不看 loader.conf：
     * Visor 没有 profile，换不出，是 Android，不是 loader.conf 的 auto-windows。LoaderEntryDefault 所指的 UKI 不在
     * EFI/Linux 里（去掉启动计数 +N[-M] 之后比，不分大小写；以 . 开头的 systemd-boot 不列）时它匹配不到任何条目，同
     * systemd-boot 改用 loader.conf，带 profile 的也一样 */
    {
        static const struct {
            const char *what;
            int known;
            const char *var, *loader_conf, *files, *bls, *want;
        } u[] = {
            {"UKI", 1, "arch-linux.efi", NULL, "Arch-Linux.efi", NULL, "arch-linux"},
            {"UKI, name with spaces, dots and _", 1, "my_kernel 6.1.EFI", NULL, "My_Kernel 6.1.efi", NULL, "my-kernel-6-1"},
            {"UKI from loader.conf, variables unreadable", 0, NULL, "default arch-linux.efi\n", "arch-linux.efi", NULL, "arch-linux"},
            {"UKI with a profile", 1, "arch-linux.efi@2", "timeout 5\ndefault auto-windows\n", "arch-linux.efi", NULL, GK3W_ID_ANDROID},
            {"UKI with a profile ID", 1, "Arch-Linux.EFI@lts", "timeout 5\ndefault auto-windows\n", "arch-linux.efi", NULL,
             GK3W_ID_ANDROID},
            {"UKI not on the ESP", 1, "arch-linux.efi", NULL, "other.efi", NULL, GK3W_ID_ANDROID},
            {"UKI not on the ESP, loader.conf auto-windows", 1, "arch-linux.efi", "timeout 5\ndefault auto-windows\n", "other.efi", NULL,
             GK3W_ID_WINDOWS},
            {"UKI with a profile, not on the ESP, loader.conf auto-windows", 1, "arch-linux.efi@2", "timeout 5\ndefault auto-windows\n",
             "other.efi", NULL, GK3W_ID_WINDOWS},
            {"UKI with a boot counter", 1, "arch-linux.efi", NULL, "arch-linux+3-0.efi", NULL, GK3W_ID_ANDROID},
            {"UKI with a boot counter, loader.conf auto-windows", 1, "arch-linux.efi", "timeout 5\ndefault auto-windows\n",
             "Arch-Linux+3-0.efi", NULL, GK3W_ID_ANDROID},
            {"UKI with a boot counter and a profile, loader.conf auto-windows", 1, "arch-linux.efi@1", "timeout 5\ndefault auto-windows\n",
             "arch-linux+3.efi", NULL, GK3W_ID_ANDROID},
            /* 第二处 .efi@ 之前才是文件名 */
            {"UKI whose name has .efi@ in it, with a profile, loader.conf auto-windows", 1, "arch-linux.efi@x.efi@2",
             "timeout 5\ndefault auto-windows\n", "arch-linux.efi@x.efi", NULL, GK3W_ID_ANDROID},
            /* Visor 收 .grub.efi（但当作引导程序跳过），systemd-boot 不列以 . 开头的 */
            {"UKI whose name starts with ., loader.conf auto-windows", 1, ".grub.efi", "timeout 5\ndefault auto-windows\n", ".grub.efi",
             NULL, GK3W_ID_WINDOWS},
            {"UKI that Visor takes for a boot loader", 1, "shimmy.efi", NULL, "shimmy.efi", NULL, GK3W_ID_ANDROID},
            {"UKI whose name has no letters or digits", 1, "__.efi", NULL, "__.efi", NULL, GK3W_ID_ANDROID},
            {"UKI whose name is only digits", 1, "61.efi", NULL, "61.efi", NULL, GK3W_ID_ANDROID},
            {"two UKIs with the same Visor ID", 1, "arch-linux.efi", NULL, "arch-linux.efi|Arch_Linux.efi", NULL, GK3W_ID_ANDROID},
            /* 两个都换成 systemd-boot，但 systemd-boot.efi 带 Visor 跳过的词，Visor 不收它 */
            {"the other UKI is one Visor skips", 1, "Systemd_Boot.efi", NULL, "Systemd_Boot.efi|systemd-boot.efi", NULL, "systemd-boot"},
            /* 只有 4 个字符的文件名 Visor 不去掉 .efi（config_discover.c 的 scan_uki_dir），.efi 的 ID 也是 efi */
            {"the other UKI is named .efi", 1, "efi.efi", NULL, "EFI.efi|.efi", NULL, GK3W_ID_ANDROID},
            {"UKI EFI.efi alone (control)", 1, "efi.efi", NULL, "EFI.efi", NULL, "efi"},
            {"a BLS entry with the same Visor ID", 1, "arch-linux.efi", NULL, "arch-linux.efi", "arch-linux.conf", GK3W_ID_ANDROID},
            {"a BLS entry whose ID differs in case", 1, "arch-linux.efi", NULL, "arch-linux.efi", "Arch-Linux.conf", "arch-linux"},
            {"UKI named like the Windows boot manager", 1, "Windows Boot Manager.efi", NULL, "Windows Boot Manager.efi", NULL,
             GK3W_ID_ANDROID},
        };
        for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) {
            fresh_dir(r, sizeof r, "bootmgr-default-uki");
            seed_old(r);
            if (u[i].loader_conf)
                puts_(r, "loader/loader.conf", u[i].loader_conf);
            for (const char *f = u[i].files; *f;) {
                const char *bar = strchr(f, '|');
                size_t n = bar ? (size_t)(bar - f) : strlen(f);
                char rel[300];
                snprintf(rel, sizeof rel, "EFI/Linux/%.*s", (int)n, f);
                puts_(r, rel, "uki");
                f += n + (bar != NULL);
            }
            if (u[i].bls) {
                char rel[300];
                snprintf(rel, sizeof rel, "loader/entries/%s", u[i].bls);
                puts_(r, rel, "title Arch\n");
            }
            g_var_known = u[i].known, g_var_default = u[i].var;
            run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
            g_var_known = 0, g_var_default = NULL;
            gk3w_boot_conf_make(want, sizeof want, 0, u[i].want);
            if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, u[i].want) && e.drop_var_default == u[i].known &&
                  text_is(r, GK3W_BOOT_CONF_REL, want))) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: bootmgr default, %s: scan %d run %d default '%s' drop %d\n", __FILE__, __LINE__, u[i].what,
                        sr, rr, e.default_id, e.drop_var_default);
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
        }
    }
    /* 新布局、回落路径被换回 Windows 启动管理器之后修复：boot.conf（默认 Windows）的 default= 沿用；LoaderEntryDefault 是
     * Visor 的 ID，不动 */
    fresh_dir(r, sizeof r, "bootmgr-repair");
    seed_windows(r);
    run_flow(r, GK3W_EI_APPLY, 1, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    CHECK(sr == 0 && rr == 0 && text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1)));
    put(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W);
    g_var_known = 1, g_var_default = GK3W_ID_ANDROID;
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    g_var_known = 0, g_var_default = NULL;
    CHECK(sr == 0 && rr == 0 && e.aa_change && !strcmp(e.default_id, GK3W_ID_WINDOWS) && !e.drop_var_default);
    CHECK(e.drop_timeout);   /* 原来的回落路径是 Windows 启动管理器 */
    CHECK(file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len) && text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1)));
    CHECK(op_find("replace", GK3W_BOOT_CONF_REL, 0) < 0);   /* boot.conf 没变，不写 */
    gk3w_ei_free(&e);
    /* 我们写的 boot.conf 默认 arch，而 arch.conf 已经没了：照样沿用（Visor 自己处理找不到的 ID），菜单显示 */
    gk3w_boot_conf_make(want, sizeof want, 0, "arch");
    puts_(r, GK3W_BOOT_CONF_REL, want);
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, "arch") && text_is(r, GK3W_BOOT_CONF_REL, want) && e.n_written == 0);
    gk3w_ei_free(&e);
    /* 修复引导，我们的 boot.conf 被改过、只缺结尾的 LF（记事本另存之类，Visor 照样读）：default= 沿用，不当成用户的原件
     * 留备份，重写时补上 LF */
    for (int w = 0; w < 2; w++) {
        char nolf[256];
        const char *dflt = w ? GK3W_ID_WINDOWS : "arch";
        fresh_dir(r, sizeof r, "bootmgr-repair-nolf");
        seed_windows(r);
        run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        gk3w_ei_free(&e);
        put(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W);
        gk3w_boot_conf_make(want, sizeof want, 0, dflt);
        snprintf(nolf, sizeof nolf, "%.*s", (int)strlen(want) - 1, want);
        puts_(r, GK3W_BOOT_CONF_REL, nolf);
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, dflt) && !e.bc_orig && text_is(r, GK3W_BOOT_CONF_REL, want) &&
              text_is(r, "EFI/visor/boot.conf.before-gaokun3", NULL))) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: repair, our boot.conf default=%s without the final LF: default '%s' backup %d\n", __FILE__, __LINE__,
                    dflt, e.default_id, e.bc_orig != NULL);
        } else {
            g_run++;
        }
        gk3w_ei_free(&e);
    }
    /* 修复引导，用户自己的 boot.conf 是 UTF-16LE（Windows PowerShell 5.1 的 > 写的：带 BOM、CRLF；或不带 BOM）或带 BOM 的
     * UTF-8：Visor 照样读出 default=arch，这里同样沿用（arch.conf 在），原件留成 .before-gaokun3 */
    for (int k = 0; k < 3; k++) {
        static const char u8[] = "\xEF\xBB\xBF" "default=arch\nselfheal=0\n";
        uint8_t raw[256];
        size_t rl = k < 2 ? utf16le("default=arch\r\nselfheal=0\r\n", k == 0, raw) : strlen(u8);
        if (k == 2)
            memcpy(raw, u8, rl);
        fresh_dir(r, sizeof r, "bootmgr-repair-enc");
        seed_old(r);
        put(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W);
        put(r, GK3W_BOOT_CONF_REL, raw, rl);
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        gk3w_boot_conf_make(want, sizeof want, 0, "arch");
        if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, "arch") && text_is(r, GK3W_BOOT_CONF_REL, want) &&
              file_is(r, "EFI/visor/boot.conf.before-gaokun3", raw, rl))) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: repair, user's boot.conf in %s: default '%s'\n", __FILE__, __LINE__,
                    k == 0 ? "UTF-16LE with a BOM" : k == 1 ? "UTF-16LE" : "UTF-8 with a BOM", e.default_id);
        } else {
            g_run++;
        }
        gk3w_ei_free(&e);
    }
    /* 只有 Android 的盘：boot.conf (b) 照旧不显示菜单 */
    fresh_dir(r, sizeof r, "bootmgr-android-only");
    run_flow(r, GK3W_EI_APPLY, 0, 1, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, GK3W_ID_ANDROID) && text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(0, 0)) &&
          e.n_written == 0);
    gk3w_ei_free(&e);
    /* 用户自己的 boot.conf，而回落路径上正在用的是 systemd-boot：Visor 没有在读这份 boot.conf，systemd-boot 下的默认项是
     * LoaderEntryDefault（auto-windows），换算成 Windows 启动管理器、最后删掉变量；原件照样留成 .before-gaokun3 */
    fresh_dir(r, sizeof r, "bootmgr-user-conf");
    seed_old(r);
    puts_(r, GK3W_BOOT_CONF_REL, "timeout=3\ndefault = arch  # mine\n");
    g_var_known = 1, g_var_default = "auto-windows";
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    g_var_known = 0, g_var_default = NULL;
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, GK3W_ID_WINDOWS) && e.drop_var_default &&
          text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1)) &&
          text_is(r, "EFI/visor/boot.conf.before-gaokun3", "timeout=3\ndefault = arch  # mine\n"));
    gk3w_ei_free(&e);
    /* 同样的盘，Windows 修复引导之后（回落路径是 Windows 启动管理器）：用户的 boot.conf 的 default= 沿用（arch.conf 在）；
     * LoaderEntryDefault=auto-windows 是 Visor 永远匹配不到的 systemd-boot 写法，最后删掉 */
    fresh_dir(r, sizeof r, "bootmgr-user-conf-repair");
    seed_old(r);
    put(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W);
    puts_(r, GK3W_BOOT_CONF_REL, "timeout=3\ndefault = arch  # mine\n");
    g_var_known = 1, g_var_default = "auto-windows";
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    g_var_known = 0, g_var_default = NULL;
    gk3w_boot_conf_make(want, sizeof want, 0, "arch");
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, "arch") && e.drop_var_default && text_is(r, GK3W_BOOT_CONF_REL, want) &&
          text_is(r, "EFI/visor/boot.conf.before-gaokun3", "timeout=3\ndefault = arch  # mine\n"));
    gk3w_ei_free(&e);
    /* 用户的 boot.conf 里是序号：不能沿用，按变量（读得到时）换算 */
    puts_(r, GK3W_BOOT_CONF_REL, "default=2\n");
    g_var_known = 1, g_var_default = "auto-windows";
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    g_var_known = 0, g_var_default = NULL;
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, GK3W_ID_WINDOWS) && e.drop_var_default &&
          text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1)));
    gk3w_ei_free(&e);
    /* 没写完的 boot.conf（default= 只写了一半）：不拿它的值，按 loader.conf（这里是 *-android-a.conf → Android） */
    fresh_dir(r, sizeof r, "bootmgr-partial-conf");
    seed_old(r);
    {
        char part[256];
        snprintf(part, sizeof part, "%.*s", (int)strlen(gk3w_boot_conf(1, 1)) - 5, gk3w_boot_conf(1, 1));
        puts_(r, GK3W_BOOT_CONF_REL, part);
    }
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && !e.bc_orig && !strcmp(e.default_id, GK3W_ID_ANDROID) && text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0)) &&
          text_is(r, "EFI/visor/boot.conf.before-gaokun3", NULL));
    gk3w_ei_free(&e);
}

/* 原来的默认项是 UKI、EFI/Linux 下的文件名带 ASCII 以外的字符或很长。Visor 只读文件名的前 127 个 UTF-16
 * 码元，截过之后仍以 .efi 结尾的才收；查重名照此按码元数（Windows 后端列出的名字是 UTF-8：一个汉字三个字节，BMP 以外的
 * 字符四个字节、两个码元），截过的名字也算。带 ASCII 以外字符的不换（Live 与 Windows 列出的文件名编码不同；变量两边都读成
 * UTF-8），这样的文件名照样参与查重名。主机上按 UTF-8 存文件名，同 Windows 后端；Windows 上走 gk3w 的 Win32 文件操作，文件用
 * _wfopen 建。Live 后端列出文件名的读法（vfat 按 iso8859-1 列出，Latin-1 以外的字符列成 '?'；变量同 Windows 读成 UTF-8）
 * 只在主机上模拟：Windows 上列出的名字总是 UTF-8，文件名也不能带 '?' */
static void test_bootmgr_default_uki_names(void)
{
    char r[600], want[256], zh41[160], emo127[260], emo128[260], a127[160], a128[160], cut[160], bak[160];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    size_t k;
    /* 41 个"中"在 arch-linux.efi 前面：55 个码元、UTF-8 137 字节，Visor 收它，ID 是 arch-linux */
    for (k = 0; k < 41 * 3; k += 3)
        memcpy(zh41 + k, "\xe4\xb8\xad", 3);
    snprintf(zh41 + k, sizeof zh41 - k, "arch-linux.efi");
    /* 28 个 U+1F600（四字节、两个码元）、57 或 58 个 _、arch-linux.efi：127 个码元 Visor 收；128 个时截成 …arch-linux.ef，
     * 不收 */
    for (k = 0; k < 28 * 4; k += 4)
        memcpy(emo127 + k, "\xf0\x9f\x98\x80", 4);
    memcpy(emo128, emo127, k);
    snprintf(emo127 + k, sizeof emo127 - k, "%.57sarch-linux.efi", "_________________________________________________________");
    snprintf(emo128 + k, sizeof emo128 - k, "_%.57sarch-linux.efi", "_________________________________________________________");
    /* ASCII：127 个字符 Visor 收；128 个时截掉 i，不收；131 个而前 127 个以 .efi 结尾时截成那 127 个，收（ID 同样是 arch-linux），
     * 整个名字不以 .efi 结尾的（.efi.bak）也一样 */
    memset(a127, '_', 113);
    snprintf(a127 + 113, sizeof a127 - 113, "arch-linux.efi");
    memset(a128, '_', 114);
    snprintf(a128 + 114, sizeof a128 - 114, "arch-linux.efi");
    memset(cut, '_', 113);
    snprintf(cut + 113, sizeof cut - 113, "arch-linux.efi.efi");
    memset(bak, '_', 113);
    snprintf(bak + 113, sizeof bak - 113, "arch-linux.efi.bak");
    CHECK(strlen(zh41) == 137 && strlen(emo127) == 183 && strlen(emo128) == 184 && strlen(a127) == 127 && strlen(a128) == 128 &&
          strlen(cut) == 131 && strlen(bak) == 131);
    {
        const struct {
            const char *what;
            int known;
            const char *var, *loader_conf, *uki, *other, *want;
        } c[] = {
            {"another UKI with 41 CJK characters before the same name (55 code units)", 1, "arch-linux.efi", NULL, "arch-linux.efi",
             zh41, GK3W_ID_ANDROID},
            {"another UKI of 127 code units, 28 of its characters outside the BMP", 1, "arch-linux.efi", NULL, "arch-linux.efi", emo127,
             GK3W_ID_ANDROID},
            {"another UKI of 128 code units, 28 of its characters outside the BMP (cut, Visor skips it)", 1, "arch-linux.efi", NULL,
             "arch-linux.efi", emo128, "arch-linux"},
            {"another UKI of 127 ASCII characters", 1, "arch-linux.efi", NULL, "arch-linux.efi", a127, GK3W_ID_ANDROID},
            {"another UKI of 128 ASCII characters (cut, Visor skips it)", 1, "arch-linux.efi", NULL, "arch-linux.efi", a128, "arch-linux"},
            {"another UKI of 131 characters whose first 127 end in .efi (cut, Visor takes it)", 1, "arch-linux.efi", NULL, "arch-linux.efi",
             cut, GK3W_ID_ANDROID},
            {"another file of 131 characters ending in .efi.bak, whose first 127 end in .efi (cut, Visor takes it)", 1, "arch-linux.efi",
             NULL, "arch-linux.efi", bak, GK3W_ID_ANDROID},
            /* 截过的名字前面另加的 '?'：盘上没有叫那 127 个字符的文件，值不换（值长于 64 个字符，也不改用 loader.conf） */
            {"the only UKI is cut, and the value is its first 127 characters", 1, a127, NULL, cut, NULL, GK3W_ID_ANDROID},
            {"the UKI's name has CJK characters", 1, zh41, NULL, zh41, NULL, GK3W_ID_ANDROID},
            {"the UKI's name has a Latin-1 letter", 1, "Caf\xc3\xa9-linux.efi", NULL, "Caf\xc3\xa9-linux.efi", NULL, GK3W_ID_ANDROID},
            {"the UKI's name has a Latin-1 letter, loader.conf, variables unreadable", 0, NULL, "default Caf\xc3\xa9-linux.efi\n",
             "Caf\xc3\xa9-linux.efi", NULL, GK3W_ID_ANDROID},
#ifndef _WIN32
            {"Live: the name listed in Latin-1", 1, "Caf\xc3\xa9-linux.efi", NULL, "Caf\xe9-linux.efi", NULL, GK3W_ID_ANDROID},
            {"Live: a CJK name listed with ?", 1, "\xe4\xb8\xad" "arch-linux.efi", NULL, "?arch-linux.efi", NULL, GK3W_ID_ANDROID},
            /* systemd-boot 的通配写法恰好对上 Live 列成 ? 的名字：不换（plain_ascii） */
            {"Live: a glob value equal to a name listed with ?", 1, "?arch-linux.efi", NULL, "?arch-linux.efi", NULL, GK3W_ID_ANDROID},
            {"Live: another UKI listed in Latin-1 before the same name", 1, "arch-linux.efi", NULL, "arch-linux.efi", "\xe9" "arch-linux.efi",
             GK3W_ID_ANDROID},
#endif
        };
        for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
            char a[300], b[300], d[700];
            fresh_dir(r, sizeof r, "bootmgr-default-uki-name");
            seed_old(r);
            if (c[i].loader_conf)
                puts_(r, "loader/loader.conf", c[i].loader_conf);
            snprintf(d, sizeof d, "%s/EFI/Linux", r);
            mkdirs(d);
            snprintf(a, sizeof a, "EFI/Linux/%s", c[i].uki);
            put_u8(r, a, "uki");
            if (c[i].other) {
                snprintf(b, sizeof b, "EFI/Linux/%s", c[i].other);
                put_u8(r, b, "uki2");
            }
            g_var_known = c[i].known, g_var_default = c[i].var;
            run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
            g_var_known = 0, g_var_default = NULL;
            gk3w_boot_conf_make(want, sizeof want, 0, c[i].want);
            if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, c[i].want) && e.drop_var_default == c[i].known &&
                  text_is(r, GK3W_BOOT_CONF_REL, want))) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: bootmgr default, %s: scan %d run %d default '%s' drop %d\n", __FILE__, __LINE__, c[i].what,
                        sr, rr, e.default_id, e.drop_var_default);
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
            unput_u8(r, a);
            if (c[i].other)
                unput_u8(r, b);
        }
    }
}

/* 回落路径上正在用的是 systemd-boot、而 EFI/visor/boot.conf 是以前装新布局时留下的（之后降级、用旧安装器重装；
 * bootmgr 在换上 Visor 之前中断）：Visor 没有在读它，原来的默认项是 systemd-boot 下的（LoaderEntryDefault，没有就
 * loader.conf），不是 boot.conf 里过时的 default=。bootmgr 在换上 Visor 之后、删 EFI 变量之前中断时回落路径已是 Visor，
 * boot.conf 的 default= 沿用，留下的 systemd-boot 写法的 LoaderEntryDefault 最后删掉 */
static void test_bootmgr_default_sd_live(void)
{
    char r[600], want[256];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    /* 以前装新布局写的 boot.conf (a)（默认 Android），之后在 systemd-boot 下把默认改成了 Windows */
    fresh_dir(r, sizeof r, "bootmgr-stale-a");
    seed_old(r);
    puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0));
    g_var_known = 1, g_var_default = "auto-windows";
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    g_var_known = 0, g_var_default = NULL;
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, GK3W_ID_WINDOWS) && e.drop_var_default && !e.bc_orig &&
          text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1)) && text_is(r, "EFI/visor/boot.conf.before-gaokun3", NULL));
    gk3w_ei_free(&e);
    /* 反过来：留下的是 (c)（默认 Windows），systemd-boot 下没有变量、loader.conf 默认 *-android-a.conf：Android */
    fresh_dir(r, sizeof r, "bootmgr-stale-c");
    seed_old(r);
    puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1));
    g_var_known = 1, g_var_default = NULL;
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    g_var_known = 0;
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, GK3W_ID_ANDROID) && !e.drop_var_default &&
          text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0)));
    gk3w_ei_free(&e);
    /* 回落路径上的 systemd-boot 认不出版本标记、但与随带的那一份字节相同：同样是正在用的 systemd-boot */
    {
        uint8_t *sd = g_bs.sd, plain[sizeof SD];
        size_t sdl = g_bs.sd_len;
        memset(plain, 7, sizeof plain);
        memcpy(plain, "MZ", 2);
        g_bs.sd = plain, g_bs.sd_len = sizeof plain;
        fresh_dir(r, sizeof r, "bootmgr-stale-plain-sd");
        seed_old(r);
        put(r, "EFI/BOOT/BOOTAA64.EFI", plain, sizeof plain);
        puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0));
        g_var_known = 1, g_var_default = "auto-windows";
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        g_var_known = 0, g_var_default = NULL;
        g_bs.sd = sd, g_bs.sd_len = sdl;
        CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, GK3W_ID_WINDOWS) && e.drop_var_default);
        gk3w_ei_free(&e);
    }
    /* 读不了变量，loader.conf 默认 arch.conf：arch，而不是留下的 boot.conf 里的 gk3-android */
    fresh_dir(r, sizeof r, "bootmgr-stale-loader");
    seed_old(r);
    puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0));
    puts_(r, "loader/loader.conf", "timeout 5\ndefault arch.conf\n");
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    gk3w_boot_conf_make(want, sizeof want, 0, "arch");
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, "arch") && !e.drop_var_default && text_is(r, GK3W_BOOT_CONF_REL, want));
    gk3w_ei_free(&e);
    /* bootmgr 写好 boot.conf 之后中断（boot.conf 已按 LoaderEntryDefault=arch.conf 写好，回落路径还是 systemd-boot），重跑：
     * 仍按变量得到 arch，这次最后删掉变量 */
    for (int stop_visor = 0; stop_visor <= 1; stop_visor++) {
        fresh_dir(r, sizeof r, "bootmgr-rerun");
        seed_old(r);
        g_var_known = 1, g_var_default = "arch.conf";
        setenv("GK3_TEST_ESP_STOP", stop_visor ? "bootmgr-visor" : "bootmgr-boot-conf", 1);
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        unsetenv("GK3_TEST_ESP_STOP");
        gk3w_ei_free(&e);
        CHECK(sr == 0 && rr == -1 && text_is(r, GK3W_BOOT_CONF_REL, want) &&
              (stop_visor ? file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len) : file_is(r, "EFI/BOOT/BOOTAA64.EFI", SD, sizeof SD)));
        /* 换上 Visor 之后中断：回落路径已是 Visor，boot.conf 的 default=arch 沿用；arch.conf 这个 systemd-boot 写法 Visor
         * 认不得，同样最后删掉 */
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        g_var_known = 0, g_var_default = NULL;
        if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, "arch") && e.drop_var_default && text_is(r, GK3W_BOOT_CONF_REL, want) &&
              file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len))) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: re-run after stopping at %s: default '%s' drop %d\n", __FILE__, __LINE__,
                    stop_visor ? "bootmgr-visor" : "bootmgr-boot-conf", e.default_id, e.drop_var_default);
        } else {
            g_run++;
        }
        gk3w_ei_free(&e);
    }
    /* 回落路径已是 Visor、boot.conf 默认 arch：LoaderEntryDefault 是 Visor 的 ID 时不动（照旧优先于 boot.conf）；是
     * systemd-boot 写法（.conf 结尾、@ 开头、.efi 结尾或含 .efi@、auto-*、通配）时删掉；除通配外，恰好是盘上一个 BLS
     * 条目在 Visor 下的 ID（<值>.conf，不限长度与字符；Visor 读目录项只拷前 159 个码元，更长的条目它读不到）时不动；auto-*
     * 恰好是 EFI/Linux 下一个 UKI 在 Visor 下的 ID 时也不动（Visor 收 auto-linux.efi、Auto Kernel.efi，ID 是小写的
     * auto-linux、auto-kernel；auto-grub.efi 它当作引导程序跳过；ID 长于 64 个字符的、截到 127 个码元之后才以 .efi 结尾的
     * 文件同样算） */
    {
        char x70[80], kbak[140], y60[70], z154[160], z155[160], p[200];
        memcpy(x70, "auto-", 5), memset(x70 + 5, 'x', 70), x70[75] = 0;
        memcpy(kbak, "auto-k", 6), memset(kbak + 6, '_', 117), memcpy(kbak + 123, ".efi.bak", 9);
        memcpy(y60, "auto-", 5), memset(y60 + 5, 'y', 60), y60[65] = 0;
        memcpy(z154, "auto-", 5), memset(z154 + 5, 'z', 149), z154[154] = 0;
        memcpy(z155, "auto-", 5), memset(z155 + 5, 'z', 150), z155[155] = 0;
        const struct {
            const char *var;
            int drop;
        } v[] = {
            {"fedora", 0}, {GK3W_ID_WINDOWS, 0}, {GK3W_ID_ANDROID, 0}, {"arch.conf", 1}, {"ARCH.CONF", 1}, {"auto-windows", 1},
            {"auto-efi-shell", 1}, {"*-android-a.conf", 1}, {"gk3boot-android-?", 1}, {"auto-mine", 0},
            {"@saved", 1}, {"arch-linux.efi", 1}, {"ARCH-LINUX.EFI", 1}, {"arch-linux.efi@2", 1},
            {"@mine", 0}, {"mine.efi", 0}, {"mine.conf", 0}, {"Mine.efi", 1},
            {"auto-linux", 0}, {"auto-kernel", 0}, {"Auto-Linux", 1}, {"auto-grub", 1}, {"auto-linux.efi", 1},
            {x70, 0}, {"auto-k", 0}, {y60, 0}, {"my entry.conf", 0},
#ifndef _WIN32
            /* 路径会长过 Windows 的 MAX_PATH：只在主机上 */
            {z154, 0}, {z155, 1},
#endif
        };
        CHECK(strlen(kbak) == 131 && strlen(y60) == 65);
        for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
            fresh_dir(r, sizeof r, "bootmgr-visor-var");
            seed_windows(r);
            run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
            gk3w_ei_free(&e);
            puts_(r, GK3W_BOOT_CONF_REL, want);
            puts_(r, "loader/entries/arch.conf", "title Arch\n");
            puts_(r, "loader/entries/auto-mine.conf", "title Mine\n");
            /* Visor 下 ID 为 @mine、mine.efi、mine.conf 的 BLS 条目（Visor 区分大小写，Mine.efi 匹配不到）；ID 长于 64 个字符、
             * 带空格的；名字 159 与 160 个字符的。EFI/Linux 下的 UKI，最后两个在 Visor 下的 ID 是 auto-<70 个 x> 与 auto-k */
            puts_(r, "loader/entries/@mine.conf", "title Mine 2\n");
            puts_(r, "loader/entries/mine.efi.conf", "title Mine 3\n");
            puts_(r, "loader/entries/mine.conf.conf", "title Mine 4\n");
            snprintf(p, sizeof p, "loader/entries/%s.conf", y60);
            puts_(r, p, "title Mine 5\n");
            puts_(r, "loader/entries/my entry.conf.conf", "title Mine 6\n");
#ifndef _WIN32
            snprintf(p, sizeof p, "loader/entries/%s.conf", z154);
            puts_(r, p, "title Mine 7\n");
            snprintf(p, sizeof p, "loader/entries/%s.conf", z155);
            puts_(r, p, "title Mine 8\n");
#endif
            puts_(r, "EFI/Linux/arch-linux.efi", "uki");
            puts_(r, "EFI/Linux/auto-linux.efi", "uki");
            puts_(r, "EFI/Linux/Auto Kernel.efi", "uki");
            puts_(r, "EFI/Linux/auto-grub.efi", "uki");
            snprintf(p, sizeof p, "EFI/Linux/%s.efi", x70);
            puts_(r, p, "uki");
            snprintf(p, sizeof p, "EFI/Linux/%s", kbak);
            puts_(r, p, "uki");
            g_var_known = 1, g_var_default = v[i].var;
            run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
            g_var_known = 0, g_var_default = NULL;
            if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, "arch") && e.drop_var_default == v[i].drop && e.n_written == 0)) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: Visor, LoaderEntryDefault '%s': default '%s' drop %d\n", __FILE__, __LINE__, v[i].var,
                        e.default_id, e.drop_var_default);
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
        }
    }
}

/* 以前装新布局写了 boot.conf，之后降级、用旧安装器重装过（旧布局的条目与 systemd-boot 回到盘上，EFI/visor/ 原样
 * 留下），再之后 Windows 修复引导把回落路径换回了 Windows 启动管理器（或回落路径不在了、换成了别的引导程序），这时修复：
 * 我们写的 boot.conf 与清理要删或停用的旧布局 Android 条目并存，已经过时，原来的默认项是 systemd-boot 下设的
 * （LoaderEntryDefault，没有就 loader.conf）。回落路径是 Visor 时它在读 boot.conf，照旧沿用。过时的 boot.conf 在清理
 * 删除旧条目之前就换成新的：清理之后、写 Visor 的资源与 boot.conf 之前中断再重跑，也不会再沿用它 */
static void test_bootmgr_default_stale(void)
{
    char r[600], want[256], p[700];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    static const struct {
        const char *what;
        int def_win;                    /* 留下的 boot.conf：0 是 (a)（默认 Android），1 是 (c)（默认 Windows） */
        int fb;                         /* 回落路径：0 Windows 启动管理器，1 不在，2 别的引导程序 */
        int known;
        const char *var, *loader_conf;  /* loader_conf：NULL 不改 seed_old 的那份（*-android-a.conf） */
        const char *want;
        int drop;
    } c[] = {
        {"(a), LoaderEntryDefault auto-windows", 0, 0, 1, "auto-windows", NULL, GK3W_ID_WINDOWS, 1},
        {"(c), no LoaderEntryDefault, loader.conf *-android-a.conf", 1, 0, 1, NULL, NULL, GK3W_ID_ANDROID, 0},
        {"(a), variables unreadable, loader.conf auto-windows", 0, 0, 0, NULL, "timeout 5\ndefault auto-windows\n", GK3W_ID_WINDOWS, 0},
        {"(a), LoaderEntryDefault arch.conf", 0, 0, 1, "arch.conf", NULL, "arch", 1},
        {"(c), fallback missing, variables unreadable", 1, 1, 0, NULL, NULL, GK3W_ID_ANDROID, 0},
        {"(a), another boot loader on the fallback, LoaderEntryDefault auto-windows", 0, 2, 1, "auto-windows", NULL, GK3W_ID_WINDOWS, 1},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        fresh_dir(r, sizeof r, "bootmgr-stale-repair");
        seed_old(r);
        puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, c[i].def_win));
        if (c[i].fb == 1) {
            snprintf(p, sizeof p, "%s/EFI/BOOT/BOOTAA64.EFI", r);
            unlink(p);
        } else {
            put(r, "EFI/BOOT/BOOTAA64.EFI", c[i].fb ? G : W, c[i].fb ? sizeof G : sizeof W);
        }
        if (c[i].loader_conf)
            puts_(r, "loader/loader.conf", c[i].loader_conf);
        g_var_known = c[i].known, g_var_default = c[i].var;
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        g_var_known = 0, g_var_default = NULL;
        gk3w_boot_conf_make(want, sizeof want, 0, c[i].want);
        if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, c[i].want) && e.drop_var_default == c[i].drop && e.bc_early && !e.bc_orig &&
              text_is(r, GK3W_BOOT_CONF_REL, want) && text_is(r, "EFI/visor/boot.conf.before-gaokun3", NULL) &&
              file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len))) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: stale boot.conf, %s: scan %d run %d default '%s' drop %d early %d\n", __FILE__, __LINE__,
                    c[i].what, sr, rr, e.default_id, e.drop_var_default, e.bc_early);
        } else {
            g_run++;
        }
        gk3w_ei_free(&e);
    }
    /* 旧布局的 Android 条目只剩一个直连条目（另一个 machine-id 的，linux 行没改过，清理要删）：同样过时。不算的：带启动计数的
     * 直连条目、linux 行改过的直连条目（清理都不动它们，新布局装完之后也可能还在）、只有 .conf.staged 半成品。loader.conf
     * 默认 Windows、读不了变量，过时就是 Windows，沿用 boot.conf (a) 就是 Android */
    for (int k = 0; k < 4; k++) {
        static const char *const what[] = {"a direct entry", "a direct entry with a boot counter", "a .conf.staged leftover",
                                           "a direct entry whose linux line was changed"};
        char body[640];
        fresh_dir(r, sizeof r, "bootmgr-stale-only");
        seed_windows(r);
        puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0));
        puts_(r, "loader/loader.conf", "timeout 5\ndefault auto-windows\n");
        old_direct(body, sizeof body, OMID, 'a');
        if (k == 2)
            snprintf(p, sizeof p, "loader/entries/gk3boot-android-b.conf.staged");
        else
            snprintf(p, sizeof p, "loader/entries/%s-android-a%s.conf", OMID, k == 1 ? "+3" : "");
        if (k == 3)
            snprintf(body, sizeof body, "title Android\nlinux /%s/android/slot_a/Image-custom\n", OMID);
        puts_(r, p, body);
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, k ? GK3W_ID_ANDROID : GK3W_ID_WINDOWS) && e.bc_early == !k &&
              text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, !k)))) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: our boot.conf next to only %s: default '%s' early %d\n", __FILE__, __LINE__, what[k],
                    e.default_id, e.bc_early);
        } else {
            g_run++;
        }
        gk3w_ei_free(&e);
    }
    /* 对照：回落路径是 Visor（它每次开机都读 boot.conf）：沿用 boot.conf 的 default=，auto-windows 是 Visor 永远匹配不到的
     * systemd-boot 写法，最后删掉 */
    fresh_dir(r, sizeof r, "bootmgr-stale-visor");
    seed_old(r);
    put(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len);
    puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0));
    g_var_known = 1, g_var_default = "auto-windows";
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    g_var_known = 0, g_var_default = NULL;
    CHECK(sr == 0 && rr == 0 && !strcmp(e.default_id, GK3W_ID_ANDROID) && e.drop_var_default && !e.bc_early &&
          text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0)));
    gk3w_ei_free(&e);
    /* 一次跑完：新的 boot.conf 在删除与停用旧条目之前写好，之后不再写第二次 */
    fresh_dir(r, sizeof r, "bootmgr-stale-order");
    seed_old(r);
    put(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W);
    puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0));
    g_var_known = 1, g_var_default = "auto-windows";
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    g_var_known = 0, g_var_default = NULL;
    {
        long bcw = op_find("replace", GK3W_BOOT_CONF_REL, 0), first = -1;
        for (size_t i = 0; i < g_nops && first < 0; i++)
            if (!strncmp(g_ops[i], "remove loader/entries/", 22))
                first = (long)i;
        CHECK(sr == 0 && rr == 0 && bcw >= 0 && first > bcw && op_find("replace", GK3W_BOOT_CONF_REL, (size_t)bcw + 1) < 0);
        CHECK(text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1)));
    }
    gk3w_ei_free(&e);
    /* 写好 gk3-android.conf、把 loader.conf 里我们的 default 行改成 default gk3-android.conf、清理、删掉这一行、写好 boot.conf
     * 之后各中断（断电）一次再重跑：仍是 systemd-boot 下设的 Windows。清理之后旧条目已删、boot.conf 已是新的 */
    {
        static const char *const st[] = {"bootmgr-entry", "bootmgr-loader-conf", "bootmgr-cleanup", "bootmgr-loader-strip",
                                         "bootmgr-boot-conf"};
        for (size_t i = 0; i < sizeof st / sizeof st[0]; i++) {
            fresh_dir(r, sizeof r, "bootmgr-stale-cut");
            seed_old(r);
            put(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W);
            puts_(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 0));
            g_var_known = 1, g_var_default = "auto-windows";
            setenv("GK3_TEST_ESP_STOP", st[i], 1);
            run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
            unsetenv("GK3_TEST_ESP_STOP");
            gk3w_ei_free(&e);
            CHECK(sr == 0 && rr == -1 && file_is(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W));
            if (i > 1)
                CHECK(!old_entries_present(r) && text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1)));
            run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
            g_var_known = 0, g_var_default = NULL;
            if (!(sr == 0 && rr == 0 && !strcmp(e.default_id, GK3W_ID_WINDOWS) && e.drop_var_default &&
                  text_is(r, GK3W_BOOT_CONF_REL, gk3w_boot_conf(1, 1)) && file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len))) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: stale boot.conf, re-run after stopping at %s: default '%s' drop %d\n",
                        __FILE__, __LINE__, st[i], e.default_id, e.drop_var_default);
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
        }
    }
}

/* 写入本机磁盘的安装器分区（ESP 上还没有 Android）：只写 Visor、资源与 boot.conf (c) */
static void test_media(void)
{
    char r[600];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    static const char *const want[] = {"EFI/BOOT/BOOTAA64.EFI", "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", "EFI/Microsoft/Boot/bootmgfw.efi",
                                       "EFI/gk3test/hello.txt", "EFI/visor/boot.conf", "EFI/visor/icons/linux.png",
                                       "EFI/visor/icons/windows.png", "EFI/visor/logo.png"};
    fresh_dir(r, sizeof r, "media");
    seed_windows(r);
    run_flow(r, GK3W_EI_MEDIA, 0, 0, &e, &sr, &rr, &t);
    /* 回落路径由 Windows 启动管理器换成 Visor：media 同样删 LoaderConfigTimeout（win/media.c 按 drop_timeout） */
    CHECK(sr == 0 && rr == 0 && !e.android && e.windows && e.aa_change && e.drop_timeout);
    CHECK(tree_is(r, want, sizeof want / sizeof want[0]));
    CHECK(text_is(r, "EFI/visor/boot.conf", gk3w_boot_conf(1, 1)) && file_is(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", W, sizeof W));
    gk3w_ei_free(&e);
    /* 之后在这块盘上装 Android：回落路径已是这份 Visor，不用再换（BitLocker 不用确认），boot.conf 换成 (a) */
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && !e.aa_change && !e.drop_timeout && !e.fb_orig && new_layout_ok(r, gk3w_boot_conf(1, 0)));
    gk3w_ei_free(&e);
    /* 回落路径上是另一个构建的 Visor（例如安装器更新之后）：换成随带的这一份，但 LoaderConfigTimeout 是在 Visor 下设的
     * （Visor 自己从不写它），不删 */
    {
        uint8_t *v2 = malloc(g_bs.visor_len + 1);
        CHECK(v2 != NULL);
        if (v2) {
            memcpy(v2, g_bs.visor, g_bs.visor_len);
            v2[g_bs.visor_len] = 'x';
            CHECK(gk3w_is_visor(v2, g_bs.visor_len + 1));
            put(r, "EFI/BOOT/BOOTAA64.EFI", v2, g_bs.visor_len + 1);
            free(v2);
        }
    }
    run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && rr == 0 && e.aa_change && !e.drop_timeout && !e.fb_orig);
    CHECK(file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len));
    CHECK(file_is(r, "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", W, sizeof W));
    gk3w_ei_free(&e);
    /* 已有 Android 的 ESP：android = 1（调用方据此不动 ESP） */
    run_flow(r, GK3W_EI_MEDIA, 0, 0, &e, &sr, &rr, &t);
    CHECK(sr == 0 && e.android);
    gk3w_ei_free(&e);
}

/* LoaderConfigTimeout 只在原来的回落路径不是 Visor 时删（安装与 bootmgr 都按 drop_timeout）：回落路径不在、是空文件、
 * 别的引导程序、用户自己的 systemd-boot 时同样要删，它们之前可能都是 systemd-boot 时期留下的值（Windows 启动管理器、随带的
 * systemd-boot 见 test_apply_windows、test_apply_old，两种 Visor 见 test_media）。安装与只换启动管理器各一遍 */
static void test_drop_timeout(void)
{
    static const char *const what[] = {"missing", "empty", "another boot loader", "the user's systemd-boot"};
    char r[600], p[700];
    gk3w_ei e;
    tfs t;
    int sr, rr;
    for (int bootmgr = 0; bootmgr < 2; bootmgr++)
        for (int k = 0; k < 4; k++) {
            fresh_dir(r, sizeof r, "drop-timeout");
            seed_old(r);
            snprintf(p, sizeof p, "%s/EFI/BOOT/BOOTAA64.EFI", r);
            if (k == 0)
                unlink(p);
            else if (k == 1)
                put(r, "EFI/BOOT/BOOTAA64.EFI", "", 0);
            else if (k == 2)
                put(r, "EFI/BOOT/BOOTAA64.EFI", G, sizeof G);
            else
                put(r, "EFI/BOOT/BOOTAA64.EFI", SD2, sizeof SD2);
            run_flow(r, bootmgr ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
            if (!(sr == 0 && rr == 0 && e.aa_change && e.drop_timeout && file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len))) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: %s, fallback path %s: scan %d run %d aa_change %d drop_timeout %d\n", __FILE__, __LINE__,
                        bootmgr ? "bootmgr" : "apply", what[k], sr, rr, e.aa_change, e.drop_timeout);
            } else {
                g_run++;
            }
            gk3w_ei_free(&e);
        }
}

/* 回落路径现在是什么（写入本机磁盘的安装介质在已有 Android 的盘上据此拒绝）：不在或空文件、Windows 启动管理器（版本资源，
 * 或与 bootmgfw.efi 字节相同）、我们的（Visor、systemd-boot，含用户自己的）、别的引导程序 */
static void test_fallback_state(void)
{
    char r[600];
    tfs t;
    fresh_dir(r, sizeof r, "fallback-state");
    tfs_init(&t, r);
    CHECK(gk3w_esp_fallback_state(&t.fs) == GK3W_FBS_MISSING);
    put(r, "EFI/BOOT/BOOTAA64.EFI", "", 0);
    CHECK(gk3w_esp_fallback_state(&t.fs) == GK3W_FBS_MISSING);
    put(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W);
    CHECK(gk3w_esp_fallback_state(&t.fs) == GK3W_FBS_WINDOWS);
    put(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len);
    CHECK(gk3w_esp_fallback_state(&t.fs) == GK3W_FBS_OURS);
    put(r, "EFI/BOOT/BOOTAA64.EFI", SD2, sizeof SD2);
    CHECK(gk3w_esp_fallback_state(&t.fs) == GK3W_FBS_OURS);
    put(r, "EFI/BOOT/BOOTAA64.EFI", G, sizeof G);
    CHECK(gk3w_esp_fallback_state(&t.fs) == GK3W_FBS_OTHER);
    /* 认不出版本资源、但与 bootmgfw.efi 字节相同：Windows 启动管理器 */
    put(r, "EFI/Microsoft/Boot/bootmgfw.efi", G, sizeof G);
    CHECK(gk3w_esp_fallback_state(&t.fs) == GK3W_FBS_WINDOWS);
}

/* 旧布局的盘上已有一份坏了的 gk3-android.conf：以前写它时断电留下的空文件、半截，或者没有 efi 行（用户改过）。NULL：
 * 没有这个文件 */
static const char *const DAMAGED[] = {NULL, "", "title      Android\nsort-k", "title      Android\nsort-key   0gk3\n"};
#define N_DAMAGED (sizeof DAMAGED / sizeof DAMAGED[0])

static void seed_old_entry(const char *r, const char *entry)
{
    seed_old(r);
    if (entry)
        puts_(r, GK3W_ANDROID_ENTRY_REL, entry);
}

/* bootmgr 一次跑完：旧布局上已有的 gk3-android.conf 坏了也要换成正文，否则清理删掉旧条目、换上 Visor 之后 Visor 下
 * 没有能用的 Android 条目 */
static void test_bootmgr_damaged_entry(void)
{
    for (size_t k = 1; k < N_DAMAGED; k++) {
        char r[600], why[200] = "";
        gk3w_ei e;
        tfs t;
        int sr, rr;
        fresh_dir(r, sizeof r, "bootmgr-damaged");
        seed_old_entry(r, DAMAGED[k]);
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0 && new_layout_ok(r, gk3w_boot_conf(1, 0)));
        CHECK(op_find("replace", GK3W_ANDROID_ENTRY_REL, 0) >= 0);
        if (!power_cut_ok(r, SD, sizeof SD, 1, why, sizeof why)) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: bootmgr over damaged entry %zu: %s\n", __FILE__, __LINE__, k, why);
        } else {
            g_run++;
        }
        gk3w_ei_free(&e);
    }
    /* 查不了 gk3-android.conf 在不在（目录读不了）：扫描就停下（esp-unreadable），一个字节都不写 */
    {
        char r[600];
        gk3w_ei e;
        tfs t;
        int sr, rr;
        fresh_dir(r, sizeof r, "bootmgr-entry-unreadable");
        seed_old(r);
        g_kind_fails = GK3W_ANDROID_ENTRY_REL;
        run_flow(r, GK3W_EI_BOOTMGR, 0, 0, &e, &sr, &rr, &t);
        g_kind_fails = NULL;
        CHECK(sr == -1 && rr == -1 && !strcmp(t.last_code, "esp-unreadable") && g_nops == 0);
        gk3w_ei_free(&e);
    }
}

/* 每一步之后断电（GK3_TEST_ESP_STOP 的每个步骤名，见 espinst.c 的 gk3w_ei_run）：回落路径没变，或者 Visor 经条目能启动
 * 随带的第一级；bootmgr 的每一步与安装写好 gk3-android.conf 之后，回落路径没变时旧外层还要能启动 Android
 * （power_cut_ok 的 strict）。盘上另有一份坏了的 gk3-android.conf 时同样如此。ROM v1.0.0 经 OTA 升级之后的盘（旧条目已删，
 * gk3-android.conf 是正文，第一级是 ROM 带的另一个构建）：先换第一级，之后每一步旧外层都能经 gk3-android.conf 启动 Android */
static void test_power_cuts(void)
{
    static const char *const esteps[] = {"apply-loader-conf", "apply-cleanup", "apply-loader-strip", "apply-backup", "apply-stage1",
                                         "apply-entry",       "apply-assets",  "apply-boot-conf",    "apply-visor"};
    static const char *const bsteps[] = {"bootmgr-stage1",       "bootmgr-entry",     "bootmgr-loader-conf", "bootmgr-cleanup",
                                         "bootmgr-loader-strip", "bootmgr-boot-conf", "bootmgr-visor"};
    const size_t n_e = sizeof esteps / sizeof esteps[0], n_b = sizeof bsteps / sizeof bsteps[0];
    /* 前两遍安装 ROM v1.0.0 的旧布局（没有条目、条目是空文件），接着 bootmgr（DAMAGED 的每一种），最后两遍是 OTA 升级之后的盘
     * （安装、bootmgr） */
    for (size_t pass = 0; pass < 4 + N_DAMAGED; pass++) {
        int ota = pass >= 2 + N_DAMAGED, boot = ota ? pass == 3 + N_DAMAGED : pass >= 2;
        const char *entry = ota || !pass ? NULL : boot ? DAMAGED[pass - 2] : "";
        const char *const *steps = boot ? bsteps : esteps;
        size_t n = boot ? n_b : n_e;
        for (size_t i = 0; i < n; i++) {
            char r[600], why[200] = "";
            gk3w_ei e;
            tfs t;
            int sr, rr, strict = boot || i >= 5;   /* 安装从写 gk3-android.conf（esteps[5]）起 */
            fresh_dir(r, sizeof r, "cut");
            if (ota)
                seed_ota(r);
            else
                seed_old_entry(r, entry);
            g_old_seeded = old_entries_count(r);
            setenv("GK3_TEST_ESP_STOP", steps[i], 1);
            run_flow(r, boot ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
            unsetenv("GK3_TEST_ESP_STOP");
            CHECK(sr == 0 && rr == -1 && !strcmp(t.last_code, "test-stop"));
            /* 改 default 行这一步之后：已是 default gk3-android.conf，旧条目一个都还没删；删掉它这一步之后：旧条目都删了，
             * 这一行也没了 */
            if (!ota && strstr(steps[i], "-loader-conf"))
                CHECK(our_default_line(r) == OURDEF_G3 && old_entries_count(r) == g_old_seeded);
            if (!ota && strstr(steps[i], "-loader-strip"))
                CHECK(our_default_line(r) == OURDEF_NONE && !old_entries_present(r));
            if (!power_cut_ok(r, SD, sizeof SD, strict, why, sizeof why)) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: power cut after %s (pass %zu): %s\n", __FILE__, __LINE__, steps[i], pass,
                        why);
            } else {
                g_run++;
            }
            g_old_seeded = -1;
            /* 重跑能完成：结果与一次跑完相同 */
            gk3w_ei_free(&e);
            run_flow(r, boot ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
            CHECK(sr == 0 && rr == 0 && new_layout_ok(r, gk3w_boot_conf(1, 0)));
            CHECK(ota || text_is(r, "loader/loader.conf", "timeout 5\nconsole-mode keep\neditor no\n"));
            gk3w_ei_free(&e);
        }
    }
}

/* 清理删掉旧条目之后先把 ESP 整个写到介质（fs->flush），再写别的：换上 Visor 之前旧条目必须已经删掉，
 * 而各文件写入时的刷写管不到 loader/entries 的目录项。全部写完之后再写一次。刷写失败时之后的步骤一个都不做 */
static void test_flush_order(void)
{
    for (int boot = 0; boot < 2; boot++) {
        char r[600];
        gk3w_ei e;
        tfs t;
        int sr, rr;
        long last_rm = -1, f, w, wr, rp;
        fresh_dir(r, sizeof r, "flush-order");
        seed_old(r);
        run_flow(r, boot ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        CHECK(sr == 0 && rr == 0);
        for (size_t i = 0; i < g_nops; i++)
            if (!strncmp(g_ops[i], "remove ", 7) || !strncmp(g_ops[i], "rmtree ", 7))
                last_rm = (long)i;
        f = last_rm < 0 ? -1 : op_find("flush", NULL, (size_t)last_rm);
        wr = last_rm < 0 ? -1 : op_find("write", NULL, (size_t)last_rm);
        rp = last_rm < 0 ? -1 : op_find("replace", NULL, (size_t)last_rm);
        w = wr < 0 ? rp : rp < 0 ? wr : wr < rp ? wr : rp;
        /* 删除之后的第一项就是刷写，在下一步的第一次写入之前；回落路径换成 Visor 更在其后 */
        CHECK(last_rm >= 0 && f == last_rm + 1 && w > f);
        CHECK(op_find("replace", "EFI/BOOT/BOOTAA64.EFI", 0) > f);
        CHECK(g_nops > 0 && !strncmp(g_ops[g_nops - 1], "flush ", 6));
        if (last_rm < 0 || f != last_rm + 1 || w <= f)
            for (size_t i = 0; i < g_nops; i++)
                fprintf(stderr, "    op %zu: %s\n", i, g_ops[i]);
        gk3w_ei_free(&e);
        /* 删除之后刷写失败：报 esp-write，之后什么都不写，回落路径还是原来的 systemd-boot */
        fresh_dir(r, sizeof r, "flush-fails");
        seed_old(r);
        g_flush_fails = 1;
        run_flow(r, boot ? GK3W_EI_BOOTMGR : GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
        g_flush_fails = 0;
        CHECK(sr == 0 && rr == -1 && !strcmp(t.last_code, "esp-write"));
        CHECK(g_nops > 0 && !strncmp(g_ops[g_nops - 1], "flush ", 6) && file_is(r, "EFI/BOOT/BOOTAA64.EFI", SD, sizeof SD));
        gk3w_ei_free(&e);
    }
}

/* 读安装器随带的 Visor 与 gk3boot（--visor DIR、--gk3boot DIR） */
static void test_bootset_load(void)
{
    char d[600];
    tfs t;
    gk3w_bootset b;
    size_t l;
    uint8_t *x;
    fresh_dir(d, sizeof d, "visor-dir");
    put(d, "visor_aa64.efi", g_bs.visor, g_bs.visor_len);
    puts_(d, "icons/b.png", "b");
    puts_(d, "icons/a.png", "a");
    puts_(d, "icons/README", "not an icon");
    puts_(d, "logo.png", "logo");
    /* 以前的资源包里的壁纸：不装（boot.conf 不写 background=，Visor 不会显示它） */
    puts_(d, "backgrounds/default.png", "not installed");
    tfs_init(&t, d);
    memset(&b, 0, sizeof b);
    CHECK(gk3w_bootset_visor(&b, &t.fs, GK3W_TOUCHED_NO) == 0 && b.n_assets == 3);
    CHECK(b.n_assets == 3 && !strcmp(b.assets[0].rel, "icons/a.png") && !strcmp(b.assets[1].rel, "icons/b.png") &&
          !strcmp(b.assets[2].rel, "logo.png"));
    gk3w_bootset_free(&b);
    x = bin("no manifest", 10, &l);
    put(d, "visor_aa64.efi", x, l);
    free(x);
    CHECK(gk3w_bootset_visor(&b, &t.fs, GK3W_TOUCHED_NO) == -1 && !strcmp(t.last_code, "visor-missing"));
    gk3w_bootset_free(&b);

    /* gk3boot 只取第一级（与 version）：gk3boot.efi 与 fastboot.img 不读 */
    fresh_dir(d, sizeof d, "gk3boot-dir");
    puts_(d, "version", "0.4.0\n");
    put(d, "gk3boot-stage1.efi", g_bs.s1, g_bs.s1_len);
    tfs_init(&t, d);
    CHECK(gk3w_bootset_gk3boot(&b, &t.fs, GK3W_TOUCHED_NO) == 0 && !strcmp(b.ver, "0.4.0") && b.s1_len == g_bs.s1_len);
    gk3w_bootset_free(&b);
    /* 第一级的标记：版本串只是前缀（0.4.0 对 0.4.0-1-g…）、第一级 ABI 1（标记里没有 s1abi=）、ABI 不同（s1abi=20、
     * s1abi=1）、不是 PE：不认 */
    {
        static const char *const bad[] = {" gk3boot-stage1 0.4.0-1-gabc s1abi=2", " gk3boot-stage1 0.4.0 ", " gk3boot-stage1 0.4.0 s1abi=20",
                                          " gk3boot-stage1 0.4.0 s1abi=1"};
        for (size_t i = 0; i <= sizeof bad / sizeof bad[0]; i++) {
            if (i < sizeof bad / sizeof bad[0]) {
                x = bin(bad[i], 10, &l);
            } else {
                x = bin(" gk3boot-stage1 0.4.0 s1abi=2", 10, &l);
                x[0] = 'X';
            }
            put(d, "gk3boot-stage1.efi", x, l);
            free(x);
            if (gk3w_bootset_gk3boot(&b, &t.fs, GK3W_TOUCHED_NO) != -1 || strcmp(t.last_code, "gk3boot-missing")) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: first stage %zu was accepted\n", __FILE__, __LINE__, i);
            } else {
                g_run++;
            }
            gk3w_bootset_free(&b);
        }
    }
    put(d, "gk3boot-stage1.efi", g_bs.s1, g_bs.s1_len);
    puts_(d, "version", "..\n");   /* 不合版本串的规则 */
    CHECK(gk3w_bootset_gk3boot(&b, &t.fs, GK3W_TOUCHED_NO) == -1 && !strcmp(t.last_code, "gk3boot-missing"));
    gk3w_bootset_free(&b);
    puts_(d, "version", "0.4.0\n");
    {
        char p[700];
        snprintf(p, sizeof p, "%s/gk3boot-stage1.efi", d);
        unlink(p);
    }
    CHECK(gk3w_bootset_gk3boot(&b, &t.fs, GK3W_TOUCHED_NO) == -1 && !strcmp(t.last_code, "gk3boot-missing"));
    gk3w_bootset_free(&b);
}

#ifdef _WIN32
/* fs_flush 的另一种根：ESP 的根是卷名 \\?\Volume{…}\（gk3w_esp_open 找到的），上面的场景里是盘符下的目录。这里拿
 * %TEMP% 所在卷的卷名走一遍：以管理员身份运行时真的写到介质，否则打开卷被拒绝 */
static void test_flush_volume_win(void)
{
    wchar_t tmp[MAX_PATH], mp[MAX_PATH], vol[MAX_PATH];
    static gk3w_wefs x;
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    int r;
    CHECK(n > 0 && n < MAX_PATH && GetVolumePathNameW(tmp, mp, MAX_PATH) && GetVolumeNameForVolumeMountPointW(mp, vol, MAX_PATH));
    gk3w_wefs_init(&x, vol, 1);
    r = x.fs.flush(x.fs.ctx);
    CHECK(r == 0 || x.err == ERROR_ACCESS_DENIED);
    if (r)
        g_flush_denied++;
    else
        g_flush_done++;
}

/* r 下的目录 rel：deny 为 1 时拒绝所有人列目录（FILE_LIST_DIRECTORY），为 0 时放开。ESP 的 FAT 上没有 ACL，这里只是在
 * %TEMP% 所在的 NTFS 上造出列目录出错（不是"不存在"）的情形 */
static int deny_list(const char *r, const char *rel, int deny)
{
    char p[1024];
    wchar_t w[1024];
    PSECURITY_DESCRIPTOR sd = NULL;
    BOOL ok;
    snprintf(p, sizeof p, "%s/%s", r, rel);
    if (!MultiByteToWideChar(CP_UTF8, 0, p, -1, w, 1024) ||
        !ConvertStringSecurityDescriptorToSecurityDescriptorW(deny ? L"D:P(D;;0x1;;;WD)(A;OICI;FA;;;WD)" : L"D:(A;OICI;FA;;;WD)",
                                                              SDDL_REVISION_1, &sd, NULL))
        return -1;
    ok = SetFileSecurityW(w, DACL_SECURITY_INFORMATION, sd);
    LocalFree(sd);
    return ok ? 0 : -1;
}

/* Windows 卸载的 ESP 部分（扫描 → 判定 → 第 1、2 步），对 r 这棵目录树 */
static int uninstall_esp(const char *r, gk3w_uesp *u)
{
    wchar_t w[620];
    int rc;
    size_t n;
    MultiByteToWideChar(CP_UTF8, 0, r, -1, w, 600);
    for (wchar_t *p = w; *p; p++)
        if (*p == L'/')
            *p = L'\\';
    n = wcslen(w);
    w[n] = L'\\';
    w[n + 1] = 0;
    gk3w_uesp_scan(w, u);
    rc = gk3w_uesp_plan(w, u, GK3W_TOUCHED_NO);
    if (!rc)
        rc = gk3w_uesp_run(w, u);
    gk3w_uesp_free(u);
    return rc;
}

static void test_uninstall_win(void)
{
    char r[600];
    gk3w_ei e;
    gk3w_uesp u;
    tfs t;
    int sr, rr;
    static const char *const windows_only[] = {"EFI/BOOT/BOOTAA64.EFI", "EFI/Microsoft/Boot/bootmgfw.efi", "EFI/gk3test/hello.txt"};
    static const char *const shared[] = {"EFI/BOOT/BOOTAA64.EFI", "EFI/Microsoft/Boot/bootmgfw.efi", "EFI/gk3test/hello.txt",
                                         "EFI/BOOT/BOOTAA64.EFI.before-gaokun3", "EFI/visor/boot.conf", "EFI/visor/boot.conf.before-gaokun3",
                                         "EFI/visor/icons/linux.png", "EFI/visor/icons/windows.png", "EFI/visor/logo.png",
                                         "loader/entries/arch.conf"};
    static const char *const user_conf[] = {"EFI/BOOT/BOOTAA64.EFI", "EFI/Microsoft/Boot/bootmgfw.efi", "EFI/gk3test/hello.txt",
                                            "EFI/visor/boot.conf", "EFI/visor/boot.log", "EFI/visor/backgrounds/default.png"};
    static const char USER_CONF[] = "timeout=3\n";

    /* 新布局（双系统装完）：回落路径换回 Windows 启动管理器，EFI/visor、EFI/gk3boot、EFI/gk3recovery、条目与备份都删了 */
    fresh_dir(r, sizeof r, "uninstall-new");
    seed_windows(r);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    puts_(r, "EFI/gk3recovery/ramdisk.img", "recovery");
    puts_(r, "EFI/visor/boot.log", "log");
    puts_(r, "EFI/visor/backgrounds/default.png", "wallpaper installed with Visor's own install.sh");   /* 整个 EFI/visor/ 删掉时一并删 */
    puts_(r, "EFI/visor/boot.conf.tmp", "partial");
    CHECK(sr == 0 && rr == 0 && uninstall_esp(r, &u) == 0);
    CHECK(!u.foreign && u.need_restore && !u.visor_after && u.vact == GK3W_VISOR_REMOVE_ALL && u.conf_ours && !u.conf_bak && u.gk3recovery);
    CHECK(tree_is(r, windows_only, 3) && file_is(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W));
    /* 再跑一次：不变 */
    CHECK(uninstall_esp(r, &u) == 0 && !u.need_restore && tree_is(r, windows_only, 3));

    /* bootmgr 沿用了别的默认项（boot.conf 的 default= 是别的条目 ID）：照样是我们的 boot.conf，整个 EFI/visor/ 删掉 */
    fresh_dir(r, sizeof r, "uninstall-default-arch");
    seed_windows(r);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    {
        char conf[256];
        gk3w_boot_conf_make(conf, sizeof conf, 0, "arch");
        puts_(r, "EFI/visor/boot.conf", conf);
    }
    CHECK(sr == 0 && rr == 0 && uninstall_esp(r, &u) == 0 && u.conf_ours && u.vact == GK3W_VISOR_REMOVE_ALL && tree_is(r, windows_only, 3));

    /* 写入本机磁盘的安装介质之后（还没有 Android）：同样还原 */
    fresh_dir(r, sizeof r, "uninstall-media");
    seed_windows(r);
    run_flow(r, GK3W_EI_MEDIA, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    CHECK(sr == 0 && rr == 0 && uninstall_esp(r, &u) == 0 && u.vact == GK3W_VISOR_REMOVE_ALL);
    CHECK(tree_is(r, windows_only, 3) && file_is(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W));

    /* 装之前已有用户自己的 boot.conf（用户先用 Visor 自带的 install.sh 装过 Visor，它的 backgrounds/default.png 也在）、没有
     * foreign：只删安装器写的资源，boot.conf 从 .before-gaokun3 换回，Visor 的日志与用户的壁纸留着（换回的 boot.conf 可能
     * 还引用它） */
    fresh_dir(r, sizeof r, "uninstall-user-conf");
    seed_windows(r);
    puts_(r, "EFI/visor/boot.conf", USER_CONF);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    puts_(r, "EFI/visor/boot.log", "log");
    puts_(r, "EFI/visor/backgrounds/default.png", "wallpaper installed with Visor's own install.sh");
    CHECK(sr == 0 && rr == 0 && text_is(r, "EFI/visor/boot.conf.before-gaokun3", USER_CONF));
    CHECK(uninstall_esp(r, &u) == 0 && u.vact == GK3W_VISOR_REMOVE_ASSETS);
    CHECK(tree_is(r, user_conf, 6) && text_is(r, "EFI/visor/boot.conf", USER_CONF) && file_is(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W) &&
          text_is(r, "EFI/visor/backgrounds/default.png", "wallpaper installed with Visor's own install.sh"));

    /* 有 foreign（用户的 BLS 条目）：回落路径上的 Visor、资源、我们的 boot.conf 与它的备份都留着，只删 Android 的东西 */
    fresh_dir(r, sizeof r, "uninstall-foreign");
    seed_windows(r);
    puts_(r, "EFI/visor/boot.conf", USER_CONF);
    puts_(r, "loader/entries/arch.conf", "title Arch\n");
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    puts_(r, "loader/entries/gk3-android.conf.tmp", "partial");   /* 写条目时断电留下的：有 foreign、loader/ 留着时也要删 */
    CHECK(sr == 0 && rr == 0 && uninstall_esp(r, &u) == 0);
    CHECK(u.foreign && u.visor_after && u.vact == GK3W_VISOR_KEEP && !u.need_restore);
    CHECK(tree_is(r, shared, sizeof shared / sizeof shared[0]) && file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len) &&
          text_is(r, "EFI/visor/boot.conf", gk3w_boot_conf(1, 0)));
    /* boot.conf 之后被改过（不是我们的了）：从 .before-gaokun3 换回 */
    puts_(r, "EFI/visor/boot.conf", "edited\n");
    CHECK(uninstall_esp(r, &u) == 0 && u.vact == GK3W_VISOR_RESTORE_CONF && text_is(r, "EFI/visor/boot.conf", USER_CONF));

    /* 装之前 boot.conf 是我们没写完的（前一次安装写它时断电）：没有留 .before-gaokun3，卸载时整个 EFI/visor/ 删掉，
     * 不会把半截的文件换回去 */
    fresh_dir(r, sizeof r, "uninstall-partial-conf");
    seed_windows(r);
    {
        char part[64];
        snprintf(part, sizeof part, "%.40s", gk3w_boot_conf(1, 0));
        puts_(r, "EFI/visor/boot.conf", part);
    }
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    CHECK(sr == 0 && rr == 0 && text_is(r, "EFI/visor/boot.conf.before-gaokun3", NULL));
    CHECK(uninstall_esp(r, &u) == 0 && u.vact == GK3W_VISOR_REMOVE_ALL && tree_is(r, windows_only, 3));

    /* 旧布局（ROM v1.0.0，systemd-boot）照旧能卸：回落路径换回 Windows，loader/、EFI/systemd、EFI/gk3boot 与直连目录都删了；
     * 别的 machine-id 的目录与它的条目……那是别的系统的条目（foreign），所以这里先去掉它 */
    fresh_dir(r, sizeof r, "uninstall-old");
    seed_old(r);
    {
        char p[700];
        snprintf(p, sizeof p, "%s/loader/entries/arch.conf", r);
        unlink(p);
        snprintf(p, sizeof p, "%s/%s", r, OMID);
        rm_rf(p);
    }
    CHECK(uninstall_esp(r, &u) == 0 && !u.foreign && u.need_restore && u.vact == GK3W_VISOR_REMOVE_ASSETS);
    CHECK(tree_is(r, windows_only, 3) && file_is(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W));

    /* EFI/Linux 在、却列不出来（出错不是"不存在"）：看不出有没有别的系统的 UKI，按有 foreign 处理，回落路径上的 Visor、
     * 资源与我们的 boot.conf 留着，只删 Android 的东西；列得出来之后（空目录）再跑，照常还原 */
    fresh_dir(r, sizeof r, "uninstall-unlisted-uki");
    seed_windows(r);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    {
        char d[700];
        snprintf(d, sizeof d, "%s/EFI/Linux", r);
        mkdirs(d);
    }
    CHECK(sr == 0 && rr == 0 && deny_list(r, "EFI/Linux", 1) == 0);
    CHECK(uninstall_esp(r, &u) == 0 && u.foreign == 1 && u.visor_after && u.vact == GK3W_VISOR_KEEP && !u.need_restore);
    CHECK(deny_list(r, "EFI/Linux", 0) == 0);
    CHECK(file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len) && text_is(r, "EFI/visor/boot.conf", gk3w_boot_conf(1, 0)) &&
          !exists_in(r, "EFI/gk3boot") && !exists_in(r, "loader/entries/gk3-android.conf"));
    CHECK(uninstall_esp(r, &u) == 0 && !u.foreign && u.need_restore && tree_is(r, windows_only, 3) &&
          file_is(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W));

    /* loader/entries 列不出来：同样按有 foreign 处理，回落路径不动；我们的启动项删不了，报错，不当作删完了。放开之后
     * 再跑照常还原 */
    fresh_dir(r, sizeof r, "uninstall-unlisted-entries");
    seed_windows(r);
    run_flow(r, GK3W_EI_APPLY, 0, 0, &e, &sr, &rr, &t);
    gk3w_ei_free(&e);
    CHECK(sr == 0 && rr == 0 && deny_list(r, "loader/entries", 1) == 0);
    CHECK(uninstall_esp(r, &u) == -1 && u.foreign == 1 && !u.need_restore);
    CHECK(deny_list(r, "loader/entries", 0) == 0);
    CHECK(file_is(r, "EFI/BOOT/BOOTAA64.EFI", g_bs.visor, g_bs.visor_len) && text_is(r, "loader/entries/gk3-android.conf", gk3w_android_entry));
    CHECK(uninstall_esp(r, &u) == 0 && !u.foreign && tree_is(r, windows_only, 3) && file_is(r, "EFI/BOOT/BOOTAA64.EFI", W, sizeof W));
}

/* 读到的 EFI 变量值换成 UTF-8（src/win/sys.c 的 gk3w_loader_var_text）：值是 UTF-16LE；奇数长度时丢掉最后一个字节，不读
 * 缓冲区里值之后的字节（这里填的是 0xAA，最后两个字节是 0），同 Live 的 gk3l_loader_var */
static void test_loader_var_text_win(void)
{
    static const struct {
        const char *bytes;
        DWORD n;
        const char *want;
    } c[] = {
        {"a\0b\0c", 5, "ab"},
        {"\x2d\x4e" "x\0", 4, "\xe4\xb8\xad" "x"},
        {"\x2d\x4e" "x", 3, "\xe4\xb8\xad"},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        BYTE b[32];
        char out[64];
        memset(b, 0xAA, sizeof b);
        b[30] = b[31] = 0;
        memcpy(b, c[i].bytes, c[i].n);
        gk3w_loader_var_text(b, c[i].n, out, sizeof out);
        if (strcmp(out, c[i].want)) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: EFI variable of %lu bytes read as '%s'\n", __FILE__, __LINE__, (unsigned long)c[i].n, out);
        } else {
            g_run++;
        }
    }
}
#endif

int main(void)
{
#ifdef _WIN32
    const char *tmp = getenv("TEMP");
#else
    const char *tmp = getenv("TMPDIR");
#endif
    snprintf(g_base, sizeof g_base, "%s/gk3w-test-esp-%ld", tmp && *tmp ? tmp : "/tmp", (long)getpid());
    rm_rf(g_base);
    if (mkdirs(g_base)) {
        fprintf(stderr, "cannot create %s\n", g_base);
        return 1;
    }
    make_inputs();
    test_bootset_load();
    test_apply_windows();
    test_apply_fresh();
    test_apply_old();
    test_hal_rules();
    test_old_files_user_entry();
    test_unreadable_user_entry();
    test_apply_user_sdboot();
    test_partial_boot_conf();
    test_boot_conf_format();
    test_bootmgr();
    test_loader_conf_strip();
    test_bootmgr_default();
    test_bootmgr_default_uki_names();
    test_bootmgr_default_sd_live();
    test_bootmgr_default_stale();
    test_bootmgr_damaged_entry();
    test_fallback_state();
    test_media();
    test_drop_timeout();
    test_power_cuts();
    test_flush_order();
#ifdef _WIN32
    test_flush_volume_win();
    test_uninstall_win();
    test_loader_var_text_win();
#endif
    gk3w_bootset_free(&g_bs);
    if (!g_fail)
        rm_rf(g_base);
    else
        fprintf(stderr, "test trees kept in %s\n", g_base);
#ifdef _WIN32
    printf("volume flushes: %d done, %d refused (not elevated: only the volume lookup ran)\n", g_flush_done, g_flush_denied);
    printf("esp flow (Win32 file operations): %d checks, %d failed\n", g_run, g_fail);
#else
    printf("esp flow: %d checks, %d failed\n", g_run, g_fail);
#endif
    return g_fail ? 1 : 0;
}
