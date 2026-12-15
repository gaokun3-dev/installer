/* ESP 上的启动条目与 boot.conf 的文本、我们的名字与变量值、回落路径的判定、空间检查（说明见 esp.h）。 */
#include "esp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── 文本 ── */

/* 不写 options（第二级需要的由第一级与第二级自己决定；boot.conf 不写 cmdline=，外层的全局 cmdline 也不会套上来），
 * 也不写 version、machine-id、linux、initrd、devicetree */
const char gk3w_android_entry[] = "title      Android\n"
                                  "sort-key   0gk3\n"
                                  "efi        /EFI/gk3boot/gk3boot.efi\n";

/* selfheal=0：本机固件不认 NVRAM 启动项，自修复只会带来写入风险。不写 timeout=（写了 LoaderConfigTimeout 就失效）；
 * autoboot=0 时倒计时用 Visor 缺省的 5 秒。default= 按条目 ID（Visor fork 新增的读法；旧版 Visor 把非数字当作 0）。 */
#define BOOT_CONF_HEAD "# gaokun3: written once by the installer; Android does not change this file.\nselfheal=0\n"
/* 格式里固定的开头（到 autoboot= 为止）与 autoboot 之后的那一段 */
#define BOOT_CONF_FIXED BOOT_CONF_HEAD "autoboot="
#define BOOT_CONF_MID "\ndefault="
static const char boot_conf_others[] = BOOT_CONF_FIXED "0" BOOT_CONF_MID GK3W_ID_ANDROID "\n";
static const char boot_conf_android[] = BOOT_CONF_FIXED "1" BOOT_CONF_MID GK3W_ID_ANDROID "\n";
static const char boot_conf_windows[] = BOOT_CONF_FIXED "0" BOOT_CONF_MID GK3W_ID_WINDOWS "\n";

const char *gk3w_boot_conf(int others, int default_windows)
{
    /* 默认 Windows 时盘上必然有 Windows 启动管理器（调用方已查），也就总有其他系统：显示菜单 */
    if (default_windows)
        return boot_conf_windows;
    return others ? boot_conf_others : boot_conf_android;
}

static int id_char(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '+' ||
           c == '@' || c == '~' || c == '-';
}

/* b[0..n) 合条目 ID 的规则 */
static int id_bytes_ok(const uint8_t *b, size_t n)
{
    int digits = 1;
    if (n < 1 || n > GK3W_ID_MAX)
        return 0;
    for (size_t i = 0; i < n; i++) {
        if (!id_char(b[i]))
            return 0;
        if (b[i] < '0' || b[i] > '9')
            digits = 0;
    }
    return !digits;
}

int gk3w_boot_conf_id_ok(const char *id)
{
    return id && id_bytes_ok((const uint8_t *)id, strlen(id));
}

int gk3w_boot_conf_make(char *out, size_t cap, int autoboot, const char *id)
{
    int n;
    if (!gk3w_boot_conf_id_ok(id))
        return -1;
    n = snprintf(out, cap, BOOT_CONF_FIXED "%d" BOOT_CONF_MID "%s\n", autoboot ? 1 : 0, id);
    return n < 0 || (size_t)n >= cap ? -1 : n;
}

int gk3w_boot_conf_parse(const uint8_t *b, size_t n, int *autoboot, char *id)
{
    const size_t fl = strlen(BOOT_CONF_FIXED), ml = strlen(BOOT_CONF_MID);
    size_t s, e;
    if (!b || n < fl + 1 + ml + 1 || memcmp(b, BOOT_CONF_FIXED, fl) || (b[fl] != '0' && b[fl] != '1') ||
        memcmp(b + fl + 1, BOOT_CONF_MID, ml))
        return 0;
    s = fl + 1 + ml;
    /* 结尾的 LF 可以没有：用户在别的编辑器里改过 default=、去掉了最后的换行，Visor 照样读，格式仍是我们的 */
    e = b[n - 1] == '\n' ? n - 1 : n;
    if (!id_bytes_ok(b + s, e - s))
        return 0;
    if (autoboot)
        *autoboot = b[fl] - '0';
    if (id) {
        memcpy(id, b + s, e - s);
        id[e - s] = 0;
    }
    return 1;
}

int gk3w_is_our_boot_conf(const uint8_t *b, size_t n)
{
    return gk3w_boot_conf_parse(b, n, NULL, NULL);
}

/* s[0..n) 是 id 的严格前缀（不是 id 本身） */
static int strict_prefix(const uint8_t *s, size_t n, const char *id)
{
    return n < strlen(id) && !memcmp(s, id, n);
}

int gk3w_is_partial_boot_conf(const uint8_t *b, size_t n)
{
    const size_t fl = strlen(BOOT_CONF_FIXED), ml = strlen(BOOT_CONF_MID);
    size_t i;
    if (!n)
        return 1;
    /* 固定的开头 */
    if (n <= fl)
        return !memcmp(b, BOOT_CONF_FIXED, n);
    if (memcmp(b, BOOT_CONF_FIXED, fl) || (b[fl] != '0' && b[fl] != '1'))
        return 0;
    /* autoboot 之后的 "\ndefault=" */
    for (i = fl + 1; i < n && i < fl + 1 + ml; i++)
        if (b[i] != (uint8_t)BOOT_CONF_MID[i - fl - 1])
            return 0;
    if (i == n)
        return 1;
    /* 写到一半的条目 ID。boot.conf 现在一律写 .tmp 再改名，就地写入、断电时留下前缀的只有以前从未发布的开发版本，它们只写过
     * gk3-android 与 windows-boot-manager，所以只认这两个的严格前缀。ID 完整、只缺结尾 LF 的是写完了的（例如用户在记事本
     * 里改过），按 gk3w_boot_conf_parse 是我们的格式 */
    return strict_prefix(b + i, n - i, GK3W_ID_ANDROID) || strict_prefix(b + i, n - i, GK3W_ID_WINDOWS);
}

static char lower_ascii(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* Visor 读文本配置的方式（Visor 的 src/config/config_util.c 的 read_text_file）：去掉 UTF-8 的 BOM；以 FF FE
 * 开头、或没有 BOM 而第二个字节是 0（第一个不是）时按 UTF-16LE 读。读出的文本到第一个 NUL 为止（Visor 按 NUL 结尾的
 * 串解析）。转成单字节：ASCII 照抄，UTF-16 里的其余字符换成 0x80（UTF-8 的多字节字符本来就是 0x80 以上的字节）——都不是
 * 条目 ID 的字符，default= 里有它就不能用。返回 malloc 的缓冲（调用方 free），*out_n 是长度；内存不够返回 NULL */
static uint8_t *visor_text(const uint8_t *b, size_t n, size_t *out_n)
{
    size_t off = 0, k = 0, i;
    int u16 = 0;
    uint8_t *t;
    if (n >= 2 && b[0] == 0xFF && b[1] == 0xFE)
        u16 = 1, off = 2;
    else if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF)
        off = 3;
    else if (n >= 2 && b[1] == 0 && b[0] != 0)
        u16 = 1;
    if (!(t = malloc(n - off + 1)))
        return NULL;
    if (u16) {
        for (i = off; i + 1 < n; i += 2) {
            unsigned c = b[i] | (unsigned)b[i + 1] << 8;
            if (!c)
                break;
            t[k++] = c < 0x80 ? (uint8_t)c : 0x80;
        }
    } else {
        for (i = off; i < n && b[i]; i++)
            t[k++] = b[i];
    }
    *out_n = k;
    return t;
}

/* Visor 的 trim（src/config/config_util.c）：去掉开头的空格与制表符、结尾的空格、制表符、CR 与 LF，再去掉包住整段的一对双引号，
 * [*s, *e) */
static void visor_trim(const uint8_t **s, const uint8_t **e)
{
    while (*s < *e && (**s == ' ' || **s == '\t'))
        (*s)++;
    while (*e > *s && ((*e)[-1] == ' ' || (*e)[-1] == '\t' || (*e)[-1] == '\r' || (*e)[-1] == '\n'))
        (*e)--;
    if (*e - *s >= 2 && **s == '"' && (*e)[-1] == '"') {
        (*s)++;
        (*e)--;
    }
}

int gk3w_boot_conf_default(const uint8_t *raw, size_t rn, char *id)
{
    size_t n = 0;
    uint8_t *b = visor_text(raw, rn, &n);
    const uint8_t *p, *end;
    int found = 0;
    if (!b)
        return 0;
    p = b, end = b + n;
    /* 同 Visor 的 config_parse（src/config/config.c）：按 LF 分行，每行在第一个 CR 处截断；整行 trim（包住整行的引号也去掉），
     * # 开头的与空行不算；第一个 = 分开键与值，键再 trim */
    while (p < end) {
        const uint8_t *ls = p, *le = memchr(p, '\n', (size_t)(end - p)), *cr, *eq, *ks, *ke, *vs, *ve;
        int in_quote = 0;
        if (!le)
            le = end;
        p = le < end ? le + 1 : end;
        if ((cr = memchr(ls, '\r', (size_t)(le - ls))))
            le = cr;
        visor_trim(&ls, &le);
        if (ls == le || *ls == '#' || !(eq = memchr(ls, '=', (size_t)(le - ls))))
            continue;
        ks = ls, ke = eq;
        visor_trim(&ks, &ke);
        if (ke - ks != 7 || memcmp(ks, "default", 7))
            continue;
        /* 值里引号之外、空白之后的 # 起是注释（Visor 的 strip_inline_comment），再 trim */
        vs = eq + 1;
        for (ve = vs; ve < le; ve++) {
            if (*ve == '"')
                in_quote = !in_quote;
            else if (!in_quote && *ve == '#' && ve > vs && (ve[-1] == ' ' || ve[-1] == '\t'))
                break;
        }
        visor_trim(&vs, &ve);
        if (id_bytes_ok(vs, (size_t)(ve - vs))) {
            memcpy(id, vs, (size_t)(ve - vs));
            id[ve - vs] = 0;
            found = 1;
        } else {
            found = 0;   /* 后出现的算数：最后一个 default= 不能用就是没有 */
        }
    }
    free(b);
    return found;
}

int gk3w_loader_conf_default(const uint8_t *b, size_t n, char *out, size_t cap)
{
    const uint8_t *p = b, *end;
    int found = 0;
    if (!b || !n)
        return 0;
    /* systemd-boot 按 NUL 结尾的串解析（systemd-boot 的 line_get_key_value，src/boot/efi-string.c） */
    if (!(end = memchr(b, 0, n)))
        end = b + n;
    while (p < end) {
        const uint8_t *ls = p, *le = p, *ke, *vs, *ve;
        /* 行以 LF 或 CR 结束；去掉两头的空格与制表符，# 开头的与空行不算 */
        while (le < end && *le != '\n' && *le != '\r')
            le++;
        p = le < end ? le + 1 : end;
        while (ls < le && (*ls == ' ' || *ls == '\t'))
            ls++;
        while (le > ls && (le[-1] == ' ' || le[-1] == '\t'))
            le--;
        if (ls == le || *ls == '#')
            continue;
        /* 键与值以空白分开；只有键、没有值的行不算 */
        for (ke = ls; ke < le && *ke != ' ' && *ke != '\t'; ke++)
            ;
        if (ke == le)
            continue;
        for (vs = ke; vs < le && (*vs == ' ' || *vs == '\t'); vs++)
            ;
        ve = le;
        /* 值以引号开头、行以同一种引号结尾（双引号或单引号）：去掉这一对 */
        if ((*vs == '"' || *vs == '\'') && ve[-1] == *vs) {
            vs++;
            if (ve > vs)
                ve--;
        }
        if (ke - ls != 7 || memcmp(ls, "default", 7))
            continue;
        /* @ 开头的值只认 @saved（不分大小写），别的不用、之前的值照旧（sd:1242-1246） */
        if (vs < ve && *vs == '@') {
            static const char saved[] = "@saved";
            size_t k = 0;
            while (k < 6 && vs + k < ve && lower_ascii((char)vs[k]) == saved[k])
                k++;
            if (k < 6 || ve - vs != 6)
                continue;
        }
        if (vs < ve && (size_t)(ve - vs) < cap) {
            memcpy(out, vs, (size_t)(ve - vs));
            out[ve - vs] = 0;
            found = 1;
        } else {
            found = 0;
        }
    }
    return found;
}

int gk3w_is_our_loader_conf(const uint8_t *b, size_t n)
{
    /* 旧版安装器写的两份（默认 Android 的槽 _a；写入本机磁盘的安装介质时默认 Windows 的 auto-windows），以及
     * boot_control HAL 切槽时只把 default 改成 *-android-b.conf 的那一份（device/huawei/gaokun3 的 EspSlot.cpp） */
    static const char *const ours[3] = {
        "timeout 5\nconsole-mode keep\neditor no\ndefault *-android-a.conf\n",
        "timeout 5\nconsole-mode keep\neditor no\ndefault *-android-b.conf\n",
        "timeout 5\nconsole-mode keep\neditor no\ndefault auto-windows\n",
    };
    for (int i = 0; i < 3; i++)
        if (n == strlen(ours[i]) && !memcmp(b, ours[i], n))
            return 1;
    return 0;
}

/* ── 名字与值 ── */

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int ends_with(const char *s, size_t n, const char *suf)
{
    size_t k = strlen(suf);
    return n >= k && !memcmp(s + n - k, suf, k);
}

/* 小写拷贝；放不下或为空返回 0 */
static size_t lower_copy(const char *s, char *out, size_t cap)
{
    size_t n = strlen(s);
    if (!n || n >= cap)
        return 0;
    for (size_t i = 0; i < n; i++)
        out[i] = lower_ascii(s[i]);
    out[n] = 0;
    return n;
}

/* 去掉结尾的启动计数后缀 +N 或 +N-M（n 是不带 .conf 的名字），返回新长度 */
static size_t strip_counter(char *n, size_t len)
{
    char *plus = strrchr(n, '+');
    if (plus && is_digit(plus[1])) {
        const char *q = plus + 1;
        while (is_digit(*q))
            q++;
        if (*q == '-' && is_digit(q[1]))
            for (q++; is_digit(*q); q++)
                ;
        if (!*q) {
            *plus = 0;
            return (size_t)(plus - n);
        }
    }
    return len;
}

int gk3w_is_machine_id(const char *s)
{
    size_t n = 0;
    for (; s[n]; n++)
        if (!((s[n] >= '0' && s[n] <= '9') || (s[n] >= 'a' && s[n] <= 'f')))
            return 0;
    return n == 32;
}

/* "<32 位十六进制>-<kind>[-a|-b]"（已小写、已去掉 .conf 与计数）：是就把 machine-id 拷进 mid 并返回 1 */
static int mid_kind(const char *n, size_t len, const char *kind, int any_suffix, char mid[33])
{
    size_t kl = strlen(kind);
    const char *q;
    if (len <= 33 || n[32] != '-')
        return 0;
    memcpy(mid, n, 32);
    mid[32] = 0;
    if (!gk3w_is_machine_id(mid))
        return 0;
    q = n + 33;
    if (strncmp(q, kind, kl))
        return 0;
    q += kl;
    if (!*q)
        return 1;
    return any_suffix && q[0] == '-' && (q[1] == 'a' || q[1] == 'b') && !q[2];
}

int gk3w_our_entry_name(const char *name)
{
    char n[256], mid[33];
    size_t len = lower_copy(name, n, sizeof n);
    static const char *const kinds[] = {"android", "rescue", "recovery"};
    if (!len)
        return 0;
    if (ends_with(n, len, ".disabled"))
        n[len -= 9] = 0;
    if (!ends_with(n, len, ".conf"))
        return 0;
    n[len -= 5] = 0;
    len = strip_counter(n, len);
    if (!strncmp(n, "gk3", 3))
        return 1;
    if (!strncmp(n, "gaokun3-live", 12)) {
        const char *q = n + 12;
        if (!*q)
            return 1;
        if (*q != '-' || !is_digit(q[1]))
            return 0;
        for (q++; is_digit(*q); q++)
            ;
        return !*q;
    }
    for (size_t k = 0; k < 3; k++)
        if (mid_kind(n, len, kinds[k], 1, mid))
            return 1;
    return 0;
}

int gk3w_foreign_entry_name(const char *name)
{
    char n[256];
    size_t len = lower_copy(name, n, sizeof n);
    return len && ends_with(n, len, ".conf") && !gk3w_our_entry_name(name);
}

int gk3w_esp_others(int bootmgfw, unsigned foreign_entries, unsigned uki)
{
    return bootmgfw || foreign_entries || uki;
}

/* s 以 32 位小写十六进制开头 */
static int hex32_prefix(const char *s)
{
    for (size_t i = 0; i < 32; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return 0;
    return 1;
}

/* 直连条目的文件名 <mid>-android-<a|b><suffix>（同 HAL 的 DirectName）：是就把槽拷进 slot */
static int direct_name(const char *n, const char *suffix, char *slot)
{
    if (strlen(n) != 32 + 9 + 1 + strlen(suffix) || !hex32_prefix(n) || memcmp(n + 32, "-android-", 9) ||
        (n[41] != 'a' && n[41] != 'b') || strcmp(n + 42, suffix))
        return 0;
    *slot = n[41];
    return 1;
}

/* HAL 的 OldGk3Entry：ROM v1.0.0 的 HAL 与 postinstall 写的入口、暂存、上一版与执行端条目
 * （fnmatch 的 gk3boot-android-[ab]*.conf、gk3boot-android-[ab].conf.staged、gk3prev-android-[ab]*.conf、gk3boot-tools.conf） */
static int old_gk3_entry(const char *n)
{
    size_t len = strlen(n);
    if ((!strncmp(n, "gk3boot-android-", 16) || !strncmp(n, "gk3prev-android-", 16)) && (n[16] == 'a' || n[16] == 'b') &&
        len >= 17 + 5 && !strcmp(n + len - 5, ".conf"))
        return 1;
    return !strcmp(n, "gk3boot-android-a.conf.staged") || !strcmp(n, "gk3boot-android-b.conf.staged") ||
           !strcmp(n, "gk3boot-tools.conf");
}

/* isspace 在 C locale 下的那几个（HAL 的 Trim 与 RescueOptions 都按它） */
static int c_space(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

/* 行 [*i, e) 里跳过 CR 之后的下一个字节；到行尾返回 -1 */
static int next_no_cr(const uint8_t *c, size_t e, size_t *i)
{
    while (*i < e && c[*i] == '\r')
        ++*i;
    return *i < e ? c[(*i)++] : -1;
}

/* 条目的 linux 值与 want 相同（exact）或以 want 开头。linux 值的读法同 HAL 的 EntryValue：按 LF 分行，行里的 CR 都去掉，
 * 第一行以 "linux" 加空格或 Tab 开头的，值是 "linux" 之后去掉首尾空白的部分；没有这样的行时值是空串 */
static int linux_value_is(const uint8_t *c, size_t n, const char *want, int exact)
{
    static const char key[] = "linux";
    size_t wl = strlen(want), s = 0;
    for (;;) {
        size_t e = s, i = s, k;
        int ch = -1;
        while (e < n && c[e] != '\n')
            e++;
        for (k = 0; k < sizeof key - 1 && (ch = next_no_cr(c, e, &i)) == key[k]; k++)
            ;
        if (k == sizeof key - 1 && ((ch = next_no_cr(c, e, &i)) == ' ' || ch == '\t')) {
            while (ch >= 0 && c_space((uint8_t)ch))
                ch = next_no_cr(c, e, &i);
            for (k = 0; k < wl; k++, ch = next_no_cr(c, e, &i))
                if (ch != (uint8_t)want[k])
                    return 0;
            for (; exact && ch >= 0; ch = next_no_cr(c, e, &i))
                if (!c_space((uint8_t)ch))
                    return 0;
            return 1;
        }
        if (e >= n)
            return !wl;
        s = e + 1;
    }
}

/* 以前的安装器写的救援条目（同 HAL 的 RescueOptions 与 postinstall 的 grep）：某一行以 "options" 加空格或 Tab 开头，
 * 第 8 个字节起有 gk3.squash=/gaokun3/rescue.squashfs，其后是空白或行尾 */
static int rescue_options(const uint8_t *c, size_t n)
{
    static const char sq[] = "gk3.squash=/gaokun3/rescue.squashfs";
    const size_t ql = sizeof sq - 1;
    size_t s = 0;
    for (;;) {
        size_t e = s;
        while (e < n && c[e] != '\n')
            e++;
        if (e - s >= 8 && !memcmp(c + s, "options", 7) && (c[s + 7] == ' ' || c[s + 7] == '\t'))
            for (size_t a = s + 8; a + ql <= e; a++)
                if (!memcmp(c + a, sq, ql) && (a + ql == e || c_space(c[a + ql])))
                    return 1;
        if (e >= n)
            return 0;
        s = e + 1;
    }
}

gk3w_entry_action gk3w_entry_cleanup(const char *name, const uint8_t *conf, size_t n)
{
    char want[64], slot = 0;
    int direct, rescue = 0, recovery = 0;
    if (old_gk3_entry(name) || direct_name(name, ".conf.disabled", &slot))
        return GK3W_ENT_DELETE;
    direct = direct_name(name, ".conf", &slot);
    if (!direct) {
        if (strlen(name) <= 32 || !hex32_prefix(name))
            return GK3W_ENT_KEEP;
        rescue = !strcmp(name + 32, "-rescue.conf") || !strcmp(name + 32, "-rescue-b.conf");
        recovery = !strcmp(name + 32, "-recovery-a.conf") || !strcmp(name + 32, "-recovery-b.conf");
        if (!rescue && !recovery)
            return GK3W_ENT_KEEP;
    }
    if (!conf)
        return GK3W_ENT_READ;
    if (direct) {
        snprintf(want, sizeof want, "/%.32s/android/slot_%c/Image", name, slot);
        return linux_value_is(conf, n, want, 1) ? GK3W_ENT_DELETE : GK3W_ENT_KEEP;
    }
    snprintf(want, sizeof want, "/%.32s/android/", name);
    return linux_value_is(conf, n, want, 0) && (recovery || rescue_options(conf, n)) ? GK3W_ENT_DELETE : GK3W_ENT_KEEP;
}

/* 整行（去掉首尾空白之后的 [s, e)）恰为 want */
static int line_is(const uint8_t *b, size_t s, size_t e, const char *want)
{
    return e - s == strlen(want) && !memcmp(b + s, want, e - s);
}

size_t gk3w_loader_conf_edit(const uint8_t *b, size_t n, int retarget, uint8_t *out, size_t *out_len)
{
    /* systemd-boot 下 gk3-android.conf 的条目 ID 就是文件名（esp.h 的 gk3w_android_entry）；与旧的两种一样长 */
    static const char want[] = "default gk3-android.conf";
    static const char *const old[2] = {"default *-android-a.conf", "default *-android-b.conf"};
    size_t pos = 0, o = 0, edited = 0;
    while (pos < n) {
        size_t end = pos, s, e;
        int is_old, is_g3;
        while (end < n && b[end] != '\n')
            end++;
        if (end < n)
            end++;
        for (s = pos; s < end && c_space(b[s]); s++)
            ;
        for (e = end; e > s && c_space(b[e - 1]); e--)
            ;
        is_old = line_is(b, s, e, old[0]) || line_is(b, s, e, old[1]);
        is_g3 = line_is(b, s, e, want);
        if (retarget && is_old) {
            /* 只换中间的文字：同样长，行首行尾的空白与换行原样 */
            if (out) {
                memcpy(out + o, b + pos, s - pos);
                memcpy(out + o + (s - pos), want, strlen(want));
                memcpy(out + o + (s - pos) + strlen(want), b + e, end - e);
            }
            o += (s - pos) + strlen(want) + (end - e);
            edited++;
        } else if (!retarget && (is_old || is_g3)) {
            edited++;
        } else {
            if (out)
                memcpy(out + o, b + pos, end - pos);
            o += end - pos;
        }
        pos = end;
    }
    if (out_len)
        *out_len = o;
    return edited;
}

static int ci_contains(const uint8_t *hay, size_t n, const char *needle)
{
    size_t m = strlen(needle);
    for (size_t i = 0; i + m <= n; i++) {
        size_t k = 0;
        while (k < m && lower_ascii((char)hay[i + k]) == lower_ascii(needle[k]))
            k++;
        if (k == m)
            return 1;
    }
    return 0;
}

int gk3w_entry_refs_path(const uint8_t *conf, size_t n, const char *path)
{
    uint8_t *c;
    size_t m = 0;
    int r;
    if (!(c = malloc(n ? n : 1)))
        return -1;
    for (size_t i = 0; i < n; i++) {
        uint8_t ch = conf[i] == '\\' ? '/' : conf[i];
        if (ch == '/' && m && c[m - 1] == '/')
            continue;
        /* "/./"：已写下 "/." 再遇到斜杠时去掉那个点 */
        if (ch == '/' && m >= 2 && c[m - 1] == '.' && c[m - 2] == '/') {
            m--;
            continue;
        }
        c[m++] = ch;
    }
    /* 不带开头的斜杠比：相对路径也认，以斜杠开头的照样包含在内 */
    r = ci_contains(c, m, path[0] == '/' ? path + 1 : path);
    free(c);
    return r;
}

int gk3w_entry_refs_dir(const uint8_t *conf, size_t n, const char *dir)
{
    char needle[160];
    if ((size_t)snprintf(needle, sizeof needle, "/EFI/gk3boot/%s/", dir) >= sizeof needle)
        return 1;
    return gk3w_entry_refs_path(conf, n, needle);
}

static int ieq_ascii(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (lower_ascii(*a) != lower_ascii(*b))
            return 0;
    return *a == *b;
}

int gk3w_our_stale_oneshot(const char *v)
{
    return gk3w_our_var_value(v) && !ieq_ascii(v, GK3W_ID_ANDROID);
}

int gk3w_our_var_value(const char *v)
{
    size_t len = strlen(v), i;
    char tail[16];
    if (ieq_ascii(v, "auto-windows") || ieq_ascii(v, "gk3-windows.conf") || ieq_ascii(v, "gk3-android"))
        return 1;
    /* ^[0-9A-Za-z*?._+-]*-android-[ab]\.conf$（PowerShell 的 -match 不分大小写） */
    for (i = 0; i < len; i++) {
        char c = v[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || strchr("*?._+-", c)))
            break;
    }
    if (i == len && len >= 15) {
        for (i = 0; i < 15; i++)
            tail[i] = lower_ascii(v[len - 15 + i]);
        tail[15] = 0;
        if (!strcmp(tail, "-android-a.conf") || !strcmp(tail, "-android-b.conf"))
            return 1;
    }
    return gk3w_our_entry_name(v);
}

int gk3w_default_from_sd(const char *v, char *out)
{
    size_t n = strlen(v);
    out[0] = 0;
    if (ieq_ascii(v, "auto-windows") || ieq_ascii(v, "gk3-windows.conf") || ieq_ascii(v, GK3W_ID_WINDOWS)) {
        snprintf(out, GK3W_ID_MAX + 1, "%s", GK3W_ID_WINDOWS);
        return 1;
    }
    if (gk3w_our_var_value(v)) {
        snprintf(out, GK3W_ID_MAX + 1, "%s", GK3W_ID_ANDROID);
        return 1;
    }
    /* systemd-boot 下 BLS 条目的 ID 带 .conf，Visor 下不带 */
    if (n > 5 && ieq_ascii(v + n - 5, ".conf"))
        n -= 5;
    if (n > GK3W_ID_MAX)
        return 0;
    memcpy(out, v, n);
    out[n] = 0;
    if (!gk3w_boot_conf_id_ok(out)) {
        out[0] = 0;
        return 0;
    }
    return 2;
}

/* ── 引导程序 ── */

/* 版本资源里 key 的值是不是 value：UTF-16LE 的 "key\0"，按 4 字节对齐补 0 或 2 个字节，再接 UTF-16LE 的 "value\0" */
static int vs_string_is(const uint8_t *b, size_t n, const char *key, const char *value)
{
    uint8_t k[64], v[64];
    size_t kl = 0, vl = 0;
    for (const char *p = key;; p++) {
        k[kl++] = (uint8_t)*p;
        k[kl++] = 0;
        if (!*p)
            break;
    }
    for (const char *p = value;; p++) {
        v[vl++] = (uint8_t)*p;
        v[vl++] = 0;
        if (!*p)
            break;
    }
    for (size_t i = 0; i + kl + 2 + vl <= n; i++) {
        if (memcmp(b + i, k, kl))
            continue;
        for (size_t pad = 0; pad <= 2; pad += 2) {
            const uint8_t *q = b + i + kl;
            if (pad && (q[0] || q[1]))
                continue;
            if (!memcmp(q + pad, v, vl))
                return 1;
        }
    }
    return 0;
}

int gk3w_is_windows_boot_manager(const uint8_t *b, size_t n)
{
    return vs_string_is(b, n, "CompanyName", "Microsoft Corporation") && vs_string_is(b, n, "FileDescription", "Boot Manager");
}

static int has_tag(const uint8_t *b, size_t n, const char *tag)
{
    size_t tl = strlen(tag);
    for (size_t i = 0; i + tl <= n; i++)
        if (b[i] == (uint8_t)tag[0] && !memcmp(b + i, tag, tl))
            return 1;
    return 0;
}

int gk3w_is_systemd_boot(const uint8_t *b, size_t n)
{
    return has_tag(b, n, "#### LoaderInfo: systemd-boot ");
}

int gk3w_is_visor(const uint8_t *b, size_t n)
{
    return has_tag(b, n, "VISORFT1{");
}

/* 我们装的启动管理器（systemd-boot 或 Visor） */
static int is_our_manager(const uint8_t *b, size_t n)
{
    return b && (gk3w_is_systemd_boot(b, n) || gk3w_is_visor(b, n));
}

static int same_bytes(const uint8_t *a, size_t al, const uint8_t *b, size_t bl)
{
    return a && b && al == bl && !memcmp(a, b, al);
}

gk3w_fallback_action gk3w_fallback_decide(const uint8_t *cur, size_t cur_len, const uint8_t *w, size_t w_len,
                                          const uint8_t *bak, size_t bak_len)
{
    /* systemd-boot 或 Visor 的备份当作没有：那是我们早先装的，或者一个已经没有配置的启动管理器 */
    int bak_ok = bak && !is_our_manager(bak, bak_len);
    int bak_win = bak_ok && (same_bytes(bak, bak_len, w, w_len) || gk3w_is_windows_boot_manager(bak, bak_len));
    int cur_ours = is_our_manager(cur, cur_len);
    int cur_known = !cur || cur_ours || gk3w_is_windows_boot_manager(cur, cur_len) || same_bytes(cur, cur_len, w, w_len) ||
                    same_bytes(cur, cur_len, bak, bak_len);
    if (!cur_known)
        return bak ? GK3W_FB_LEAVE_OTHER : GK3W_FB_UNTOUCHED;   /* 没有备份：我们根本没动过回落路径 */
    if (bak_ok && !bak_win)
        return GK3W_FB_RESTORE_ORIGINAL;
    if (bak_ok || cur_ours)
        return w ? GK3W_FB_USE_W : bak_ok ? GK3W_FB_USE_BAK : GK3W_FB_NO_WINDOWS;
    if (!cur && w)
        return GK3W_FB_USE_W;   /* 回落路径不见了（例如改名替换时掉电）：放回 Windows 启动管理器 */
    return GK3W_FB_UNTOUCHED;
}

int gk3w_fallback_bak_disposable(const uint8_t *bak, size_t bak_len, const uint8_t *w, size_t w_len)
{
    if (!bak)
        return 1;
    return is_our_manager(bak, bak_len) || (w && (same_bytes(bak, bak_len, w, w_len) || gk3w_is_windows_boot_manager(bak, bak_len)));
}

gk3w_visor_action gk3w_visor_uninstall_decide(int visor_after, int conf_ours, int bak)
{
    if (visor_after)
        return !conf_ours && bak ? GK3W_VISOR_RESTORE_CONF : GK3W_VISOR_KEEP;
    /* boot.conf 是我们的就整个删除；但有 .before-gaokun3 时那是装之前别人的 boot.conf（卸载时要换回），整个删就把它也
     * 删了，所以这时只删资源、换回它 */
    return conf_ours && !bak ? GK3W_VISOR_REMOVE_ALL : GK3W_VISOR_REMOVE_ASSETS;
}

gk3w_backup_action gk3w_install_backup_decide(const uint8_t *cur, size_t cur_len, const uint8_t *w, size_t w_len,
                                              const uint8_t *bak, size_t bak_len, const uint8_t *nw, size_t nw_len,
                                              const uint8_t *sd, size_t sd_len, int foreign)
{
    int ours;
    if (!cur)
        return GK3W_BK_NONE;
    /* 我们装的启动管理器：Visor；与随带的 systemd-boot 字节相同的；别的 systemd-boot 只在 ESP 上没有别的系统时才算
     * （我们早先装的旧版）。只看标记会把用户的发行版用 bootctl install 装在回落路径上的 systemd-boot 当成我们的，
     * 换上 Visor 后就丢了 */
    ours = gk3w_is_visor(cur, cur_len) || same_bytes(cur, cur_len, sd, sd_len) || (gk3w_is_systemd_boot(cur, cur_len) && !foreign);
    if (!bak)
        return ours || same_bytes(cur, cur_len, nw, nw_len) ? GK3W_BK_NONE : GK3W_BK_SAVE;
    /* 现在的就是要装的这一份（认不出标记的也算）、备份本身、Windows 启动管理器：覆盖不丢 */
    if (ours || same_bytes(cur, cur_len, nw, nw_len) || same_bytes(cur, cur_len, bak, bak_len) ||
        gk3w_is_windows_boot_manager(cur, cur_len) || same_bytes(cur, cur_len, w, w_len))
        return GK3W_BK_NONE;
    return gk3w_fallback_bak_disposable(bak, bak_len, w, w_len) ? GK3W_BK_REPLACE : GK3W_BK_CONFLICT;
}

/* ── 空间 ── */

gk3w_esp_check gk3w_esp_space_check(const gk3w_esp_space *in)
{
    if (!in->reinstall && in->esp_size_mib > 0 && in->esp_size_mib < GK3W_ESP_MIN_SIZE_MIB)
        return GK3W_ESP_TOO_SMALL;
    if (in->free_kib < in->need_kib)
        return GK3W_ESP_FULL;
    if (in->free_kib - in->need_kib <= (int64_t)GK3W_ESP_OTA_NEED_KIB)
        return GK3W_ESP_OTA_ROOM;
    if (in->windows && in->free_kib - in->need_kib - (int64_t)GK3W_ESP_OTA_NEED_KIB < (int64_t)GK3W_ESP_WIN_RESERVE_KIB)
        return GK3W_ESP_WIN_RESERVE;
    if (in->free_kib / 1024 < (int64_t)(in->reinstall ? GK3W_ESP_REINSTALL_NEED_MIB : GK3W_ESP_NEED_MIB))
        return GK3W_ESP_FULL_MIN;
    return GK3W_ESP_OK;
}

const char *gk3w_esp_check_code(gk3w_esp_check c)
{
    switch (c) {
    case GK3W_ESP_OK: return "ok";
    case GK3W_ESP_TOO_SMALL: return "esp-too-small";
    case GK3W_ESP_FULL:
    case GK3W_ESP_FULL_MIN: return "esp-full";
    case GK3W_ESP_OTA_ROOM: return "esp-ota-room";
    case GK3W_ESP_WIN_RESERVE: return "esp-win-reserve";
    }
    return "unknown";
}
