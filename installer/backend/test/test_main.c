/* 主机单测：协议编码、空闲区计算、启动项名字与分区内容的识别、GPT 的写（与平台无关的部分）。make test 用 ASan/UBSan 跑。 */
#define _POSIX_C_SOURCE 200809L   /* dup、dup2、fileno：把 stderr 接到临时文件，读回 ERR 行 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gk3core.h"

#include "../src/blkey.h"
#include "../src/esp.h"
#include "../src/gptw.h"
#include "../src/mftplan.h"
#include "../src/layout.h"
#include "../src/proto.h"
#include "../src/release.h"

static int g_fail, g_run;

#define CHECK(c)                                                              \
    do {                                                                      \
        g_run++;                                                              \
        if (!(c)) {                                                           \
            g_fail++;                                                         \
            fprintf(stderr, "%s:%d: FAIL: %s\n", __FILE__, __LINE__, #c);     \
        }                                                                     \
    } while (0)

static void test_enc(void)
{
    char out[64];
    CHECK(gk3w_enc("Basic data partition", out, sizeof out) == 24);
    CHECK(!strcmp(out, "Basic%20data%20partition"));
    gk3w_enc("100%", out, sizeof out);
    CHECK(!strcmp(out, "100%25"));
    gk3w_enc("a\nb\rc\td", out, sizeof out);
    CHECK(!strcmp(out, "a%0Ab%0Dc%09d"));
    gk3w_enc("数据", out, sizeof out);   /* UTF-8 原样透过 */
    CHECK(!strcmp(out, "数据"));
    gk3w_enc("k=v", out, sizeof out);    /* 前端按第一个 = 切键名，值里的 = 不用编码 */
    CHECK(!strcmp(out, "k=v"));
    /* 截断时仍以 NUL 结尾，返回值是完整长度 */
    CHECK(gk3w_enc("a b", out, 3) == 5);
    CHECK(!strcmp(out, "a%"));
}

static void test_line(void)
{
    gk3w_line l = {0};
    char buf[256] = "";
    FILE *f = tmpfile();
    CHECK(f != NULL);
    if (!f)
        return;
    gk3w_line_begin(&l, "PART");
    gk3w_line_kv(&l, "name", "EFI system partition");
    gk3w_line_u64(&l, "start", 2048);
    gk3w_line_hex64(&l, "attrs", 0x8000000000000001ull);
    CHECK(gk3w_line_emit(&l, f) == 0);
    rewind(f);
    CHECK(fgets(buf, sizeof buf, f) != NULL);
    CHECK(!strcmp(buf, "PART name=EFI%20system%20partition start=2048 attrs=0x8000000000000001\n"));
    fclose(f);
    gk3w_line_free(&l);
}

/* 出厂布局（installer/live/testdata/factory/probe.txt 的内置盘；usable 区间按 512 GB 盘 1000215216 扇区算） */
static const gk3w_span factory[] = {
    {2048, 616447},          {616448, 649215},         {649216, 252307455},     {252307456, 958269439},
    {958269440, 960366591},  {960366592, 998115327},   {998115328, 1000214494},
};
#define UFIRST 34
#define ULAST (1000215216ull - 34)

static void test_free_factory(void)
{
    gk3w_span out[8];
    size_t n = 99;
    /* 开头 34..2047 与结尾那段都不到 16 MiB：一段都不报 */
    CHECK(gk3w_free_spans(UFIRST, ULAST, factory, 7, 512, 16u << 20, out, 8, &n) == GK3W_LAYOUT_OK);
    CHECK(n == 0);
    /* 门槛设成 0：两段缝隙都报出来 */
    CHECK(gk3w_free_spans(UFIRST, ULAST, factory, 7, 512, 0, out, 8, &n) == GK3W_LAYOUT_OK);
    CHECK(n == 2);
    CHECK(out[0].first == 34 && out[0].last == 2047);
    CHECK(out[1].first == 1000214495 && out[1].last == ULAST);
}

static void test_free_middle(void)
{
    /* Data 缩小 40 GiB：空闲区夹在 Data 与 WINPE 之间；输入顺序打乱，结果按起点排序 */
    gk3w_span parts[7];
    gk3w_span out[4];
    size_t n = 0;
    memcpy(parts, factory, sizeof parts);
    parts[3].last -= 40ull * 2048 * 1024;
    gk3w_span t = parts[0];
    parts[0] = parts[5];
    parts[5] = t;
    CHECK(gk3w_free_spans(UFIRST, ULAST, parts, 7, 512, 16u << 20, out, 4, &n) == GK3W_LAYOUT_OK);
    CHECK(n == 1);
    CHECK(out[0].first == parts[3].last + 1 && out[0].last == 958269439);
    CHECK(gk3w_span_bytes(out[0], 512) == 40ull << 30);
}

static void test_free_edges(void)
{
    gk3w_span out[4];
    size_t n = 0;
    gk3w_span bad[2] = {{100, 50}, {200, 300}};
    gk3w_span overlap[2] = {{100, 200}, {150, 300}};
    gk3w_span outside[1] = {{10, 2000}};
    gk3w_span full[1] = {{34, 999}};
    gk3w_span tail[1] = {{500, 999}};

    /* 空盘：整个 usable 区间 */
    CHECK(gk3w_free_spans(34, 999, NULL, 0, 512, 0, out, 4, &n) == GK3W_LAYOUT_OK);
    CHECK(n == 1 && out[0].first == 34 && out[0].last == 999);
    CHECK(gk3w_free_spans(34, 999, bad, 2, 512, 0, out, 4, &n) == GK3W_LAYOUT_EBADPART);
    CHECK(gk3w_free_spans(34, 999, overlap, 2, 512, 0, out, 4, &n) == GK3W_LAYOUT_EOVERLAP);
    CHECK(gk3w_free_spans(34, 999, outside, 1, 512, 0, out, 4, &n) == GK3W_LAYOUT_EBADPART);
    CHECK(gk3w_free_spans(34, 999, full, 1, 512, 0, out, 4, &n) == GK3W_LAYOUT_OK && n == 0);
    CHECK(gk3w_free_spans(34, 999, tail, 1, 512, 0, out, 4, &n) == GK3W_LAYOUT_OK);
    CHECK(n == 1 && out[0].first == 34 && out[0].last == 499);
    CHECK(gk3w_free_spans(999, 34, NULL, 0, 512, 0, out, 4, &n) == GK3W_LAYOUT_EINVAL);
    CHECK(gk3w_free_spans(34, 999, NULL, 0, 0, 0, out, 4, &n) == GK3W_LAYOUT_EINVAL);
    /* cap 不够：n 报全数，只写前 cap 段 */
    {
        gk3w_span three[2] = {{100, 199}, {300, 399}};
        CHECK(gk3w_free_spans(34, 999, three, 2, 512, 0, out, 1, &n) == GK3W_LAYOUT_OK);
        CHECK(n == 3 && out[0].first == 34 && out[0].last == 99);
    }
    /* usable 区间顶到 UINT64_MAX 也不溢出 */
    {
        gk3w_span top[1] = {{UINT64_MAX - 10, UINT64_MAX}};
        CHECK(gk3w_free_spans(UINT64_MAX - 100, UINT64_MAX, top, 1, 512, 0, out, 4, &n) == GK3W_LAYOUT_OK);
        CHECK(n == 1 && out[0].last == UINT64_MAX - 11);
    }
    CHECK(gk3w_span_bytes((gk3w_span){0, UINT64_MAX}, 512) == UINT64_MAX);
    CHECK(gk3w_span_bytes((gk3w_span){5, 4}, 512) == 0);
}

static void test_entry_names(void)
{
    static const char *const ours[] = {
        "0123456789abcdef0123456789abcdef-android-a.conf", "0123456789ABCDEF0123456789abcdef-Android-B.conf",
        "0123456789abcdef0123456789abcdef-rescue.conf", "0123456789abcdef0123456789abcdef-recovery-b.conf",
        "0123456789abcdef0123456789abcdef-android-a+3.conf", "0123456789abcdef0123456789abcdef-android-a+0-3.conf",
        "0123456789abcdef0123456789abcdef-android-b.conf.disabled", "gk3boot-android-a.conf", "gk3-windows.conf",
        "gk3prev-android-b+2-1.conf", "gaokun3-live.conf", "gaokun3-live-2.conf", "GAOKUN3-LIVE-10.CONF",
    };
    static const char *const theirs[] = {
        "arch.conf", "0123456789abcdef0123456789abcdef-6.12.0.conf", "0123456789abcdef0123456789abcde-android-a.conf",
        "0123456789abcdef0123456789abcdeg-android-a.conf", "0123456789abcdef0123456789abcdef-android-c.conf",
        "0123456789abcdef0123456789abcdef-android-a", "gaokun3-live-x.conf", "gaokun3-livecd.conf", "gk3.efi",
        "0123456789abcdef0123456789abcdef-android-a+.conf", "0123456789abcdef0123456789abcdef-android-a+1-.conf",
        "", ".conf", "fedora-android-a.conf",
    };
    for (size_t i = 0; i < sizeof ours / sizeof ours[0]; i++)
        CHECK(gk3w_our_entry_name(ours[i]));
    for (size_t i = 0; i < sizeof theirs / sizeof theirs[0]; i++)
        CHECK(!gk3w_our_entry_name(theirs[i]));
    /* 新布局唯一的条目 */
    CHECK(gk3w_our_entry_name("gk3-android.conf") && gk3w_our_entry_name("GK3-Android.CONF"));
    CHECK(gk3w_our_var_value("auto-windows") && gk3w_our_var_value("AUTO-Windows") && gk3w_our_var_value("gk3-windows.conf"));
    CHECK(gk3w_our_var_value("*-android-a.conf") && gk3w_our_var_value("0123456789abcdef0123456789abcdef-android-b.conf"));
    CHECK(gk3w_our_var_value("gk3boot-tools.conf"));
    /* Visor 下的条目 ID 与 systemd-boot 下的 */
    CHECK(gk3w_our_var_value("gk3-android") && gk3w_our_var_value("GK3-Android") && gk3w_our_var_value("gk3-android.conf"));
    CHECK(!gk3w_our_var_value("gk3-android-x") && !gk3w_our_var_value("windows-boot-manager") && !gk3w_our_var_value("arch"));
    CHECK(!gk3w_our_var_value("arch.conf") && !gk3w_our_var_value("auto-windows ") && !gk3w_our_var_value("") &&
          !gk3w_our_var_value("x/-android-a.conf") && !gk3w_our_var_value("@saved"));
    /* bootmgr 最后处理 EFI 变量时：gk3-android 的 OneShot 留给下一次开机，旧布局与 systemd-boot 下的值照删 */
    CHECK(!gk3w_our_stale_oneshot("gk3-android") && !gk3w_our_stale_oneshot("GK3-Android") && !gk3w_our_stale_oneshot("arch"));
    CHECK(gk3w_our_stale_oneshot("gk3-android.conf") && gk3w_our_stale_oneshot("*-android-a.conf") &&
          gk3w_our_stale_oneshot("auto-windows") && gk3w_our_stale_oneshot("gk3boot-tools.conf"));
    /* 别的系统的条目（判定其他系统、卸载的 foreign）：.conf 结尾而不是我们的 */
    for (size_t i = 0; i < sizeof ours / sizeof ours[0]; i++)
        CHECK(!gk3w_foreign_entry_name(ours[i]));
    CHECK(gk3w_foreign_entry_name("arch.conf") && gk3w_foreign_entry_name("0123456789abcdef0123456789abcdef-6.12.0.conf") &&
          gk3w_foreign_entry_name("fedora-android-a.conf") && gk3w_foreign_entry_name("Debian.CONF"));
    CHECK(!gk3w_foreign_entry_name("gk3-android.conf") && !gk3w_foreign_entry_name("arch.conf.disabled") &&
          !gk3w_foreign_entry_name("README") && !gk3w_foreign_entry_name("") && !gk3w_foreign_entry_name(".conf.x"));
    CHECK(gk3w_esp_others(1, 0, 0) && gk3w_esp_others(0, 1, 0) && gk3w_esp_others(0, 0, 2) && !gk3w_esp_others(0, 0, 0));
}

/* 清理旧布局（安装与 bootmgr）：loader/entries 里每个文件怎么办。规则同 ROM 的 HAL 迁移清理（boot_control 的 OldEntries），
 * 每个 machine-id 一样对待 */
#define M1 "0123456789abcdef0123456789abcdef"
#define M2 "fedcba9876543210fedcba9876543210"
static void test_entry_cleanup(void)
{
    static const struct {
        const char *name;
        gk3w_entry_action want;
    } t[] = {
        /* 直连、救援与 recovery 条目的名字：要看正文（哪一个 machine-id 都一样） */
        {M1 "-android-a.conf", GK3W_ENT_READ},
        {M2 "-android-b.conf", GK3W_ENT_READ},
        {M1 "-rescue.conf", GK3W_ENT_READ},
        {M1 "-rescue-b.conf", GK3W_ENT_READ},
        {M2 "-recovery-a.conf", GK3W_ENT_READ},
        {M1 "-recovery-b.conf", GK3W_ENT_READ},
        /* 停用过的直连条目：删，不看正文 */
        {M1 "-android-a.conf.disabled", GK3W_ENT_DELETE},
        {M2 "-android-b.conf.disabled", GK3W_ENT_DELETE},
        /* ROM v1.0.0 的入口（带不带启动计数）、暂存、上一版与执行端条目：删 */
        {"gk3boot-android-a.conf", GK3W_ENT_DELETE},
        {"gk3boot-android-b+0-3.conf", GK3W_ENT_DELETE},
        {"gk3boot-android-a.conf.staged", GK3W_ENT_DELETE},
        {"gk3boot-android-b.conf.staged", GK3W_ENT_DELETE},
        {"gk3prev-android-b+2.conf", GK3W_ENT_DELETE},
        {"gk3prev-android-a.conf", GK3W_ENT_DELETE},
        {"gk3boot-tools.conf", GK3W_ENT_DELETE},
        /* HAL 也不认的名字：不动。直连条目带计数、没有槽或槽不对、救援条目带 -a、recovery 不带槽、大写的 machine-id 或
         * 名字、带计数的 .staged、别的名字的 .staged、带计数的或停用的执行端条目、停用的救援条目 */
        {M1 "-android-a+3-1.conf", GK3W_ENT_KEEP},
        {M1 "-android.conf", GK3W_ENT_KEEP},
        {M1 "-android-c.conf", GK3W_ENT_KEEP},
        {M1 "-rescue-a.conf", GK3W_ENT_KEEP},
        {M1 "-recovery.conf", GK3W_ENT_KEEP},
        {M1 "-rescue.conf.disabled", GK3W_ENT_KEEP},
        {"0123456789ABCDEF0123456789abcdef-android-a.conf", GK3W_ENT_KEEP},
        {"0123456789ABCDEF0123456789abcdef-android-a.conf.disabled", GK3W_ENT_KEEP},
        {M1 "-Android-B.conf", GK3W_ENT_KEEP},
        {"GK3PREV-android-b+2.conf", GK3W_ENT_KEEP},
        {"gk3prev-android-c.conf", GK3W_ENT_KEEP},
        {"gk3boot-android-.conf", GK3W_ENT_KEEP},
        {"gk3boot-android-a+3.conf.staged", GK3W_ENT_KEEP},
        {"gk3prev-android-a.conf.staged", GK3W_ENT_KEEP},
        {"gk3boot-tools+3.conf", GK3W_ENT_KEEP},
        {"gk3boot-tools.conf.disabled", GK3W_ENT_KEEP},
        /* 新布局的条目、LiveCD、gk3probe、以前计划过的 gk3-windows.conf、别的系统、不是条目的文件：不动 */
        {"gk3-android.conf", GK3W_ENT_KEEP},
        {"gaokun3-live.conf", GK3W_ENT_KEEP},
        {"gk3probe.conf", GK3W_ENT_KEEP},
        {"gk3-windows.conf", GK3W_ENT_KEEP},
        {M2 "-6.12.0-1-arm64.conf", GK3W_ENT_KEEP},
        {"arch.conf", GK3W_ENT_KEEP},
        {"arch.conf.staged", GK3W_ENT_KEEP},
        {"notes.txt", GK3W_ENT_KEEP},
        {"", GK3W_ENT_KEEP},
    };
    /* 要看正文的：按 HAL 的 EntryValue 读 linux 行（第一行以 "linux" 加空格或 Tab 开头的，去掉行里的 CR 与值两头的空白），
     * 直连条目要恰为 /<mid>/android/slot_<槽>/Image，救援与 recovery 条目要在 /<mid>/android/ 下，救援条目另要 options 行
     * 带 gk3.squash=/gaokun3/rescue.squashfs（其后是空白或行尾） */
    static const struct {
        const char *name, *conf;
        gk3w_entry_action want;
    } body[] = {
        {M1 "-android-a.conf", "title      crDroid\nlinux      /" M1 "/android/slot_a/Image\ninitrd     /" M1 "/android/slot_a/ramdisk.img\n",
         GK3W_ENT_DELETE},
        {M2 "-android-b.conf", "linux\t/" M2 "/android/slot_b/Image \t\r\n", GK3W_ENT_DELETE},
        {M1 "-android-a.conf", "title x\r\nli\rnux /" M1 "/android/slot_a/Image\r", GK3W_ENT_DELETE},
        {M1 "-android-a.conf", "linux /" M1 "/android/slot_a/Image", GK3W_ENT_DELETE},
        /* 改过的是用户的：留着 */
        {M1 "-android-a.conf", "linux /" M1 "/android/slot_a/Image-custom\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "linux /" M1 "/android/slot_b/Image\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "linux /" M2 "/android/slot_a/Image\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "linux \\" M1 "\\android\\slot_a\\Image\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "linux /" M1 "/ANDROID/slot_a/Image\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "title only\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", " linux /" M1 "/android/slot_a/Image\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "LINUX /" M1 "/android/slot_a/Image\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "linuxefi /" M1 "/android/slot_a/Image\n", GK3W_ENT_KEEP},
        {M1 "-android-a.conf", "linux\nlinux /" M1 "/android/slot_a/Image\n", GK3W_ENT_DELETE},
        /* 只看第一行 linux：第一行改过就是用户的 */
        {M1 "-android-a.conf", "linux /mine/Image\nlinux /" M1 "/android/slot_a/Image\n", GK3W_ENT_KEEP},
        {M1 "-rescue.conf", "linux /" M1 "/android/slot_a/Image\noptions loglevel=3 gk3.squash=/gaokun3/rescue.squashfs\n", GK3W_ENT_DELETE},
        {M1 "-rescue-b.conf", "linux /" M1 "/android/slot_b/Image\noptions\tgk3.squash=/gaokun3/rescue.squashfs panic=10\n",
         GK3W_ENT_DELETE},
        {M1 "-rescue.conf", "options x=1\noptions gk3.squash=/gaokun3/rescue.squashfs\r\nlinux /" M1 "/android/slot_a/Image\n",
         GK3W_ENT_DELETE},
        /* 不是安装器写的救援条目：没有那个 options、squash 之后另有字符、linux 不在本 machine-id 的 android/ 下 */
        {M1 "-rescue.conf", "title my rescue\nlinux /" M1 "/android/slot_a/Image\noptions console=tty0\n", GK3W_ENT_KEEP},
        {M1 "-rescue.conf", "linux /" M1 "/android/slot_a/Image\noptions gk3.squash=/gaokun3/rescue.squashfs2\n", GK3W_ENT_KEEP},
        {M1 "-rescue.conf", "linux /" M1 "/android/slot_a/Image\n options gk3.squash=/gaokun3/rescue.squashfs\n", GK3W_ENT_KEEP},
        {M1 "-rescue.conf", "linux /" M1 "/rescue/vmlinuz\noptions gk3.squash=/gaokun3/rescue.squashfs\n", GK3W_ENT_KEEP},
        {M1 "-rescue.conf", "linux /" M2 "/android/slot_a/Image\noptions gk3.squash=/gaokun3/rescue.squashfs\n", GK3W_ENT_KEEP},
        {M1 "-recovery-a.conf", "title recovery\nlinux /" M1 "/android/slot_a/Image\ninitrd /" M1 "/android/slot_a/recovery-ramdisk.img\n",
         GK3W_ENT_DELETE},
        {M1 "-recovery-b.conf", "title recovery\nlinux /" M1 "/recovery/Image\n", GK3W_ENT_KEEP},
        {M1 "-recovery-b.conf", "title recovery\n", GK3W_ENT_KEEP},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (gk3w_entry_cleanup(t[i].name, NULL, 0) != t[i].want) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: gk3w_entry_cleanup(%s) = %d, want %d\n", __FILE__, __LINE__, t[i].name,
                    gk3w_entry_cleanup(t[i].name, NULL, 0), t[i].want);
        } else {
            g_run++;
        }
    for (size_t i = 0; i < sizeof body / sizeof body[0]; i++) {
        gk3w_entry_action act = gk3w_entry_cleanup(body[i].name, (const uint8_t *)body[i].conf, strlen(body[i].conf));
        if (act != body[i].want) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: gk3w_entry_cleanup(%s, case %zu) = %d, want %d\n", __FILE__, __LINE__, body[i].name, i,
                    act, body[i].want);
        } else {
            g_run++;
        }
    }
    /* 值里有 NUL：不相等（HAL 的 std::string 照样比） */
    {
        static const char nul[] = "linux /" M1 "/android/slot_a/Image\0x\n";
        CHECK(gk3w_entry_cleanup(M1 "-android-a.conf", (const uint8_t *)nul, sizeof nul - 1) == GK3W_ENT_KEEP);
        CHECK(gk3w_entry_cleanup(M1 "-android-a.conf", (const uint8_t *)nul, sizeof nul - 4) == GK3W_ENT_DELETE);
    }
    {
        static const char conf[] = "title x\nefi /efi/GK3BOOT/0.3.0/gk3boot.efi\n";
        CHECK(gk3w_entry_refs_dir((const uint8_t *)conf, sizeof conf - 1, "0.3.0"));
        CHECK(!gk3w_entry_refs_dir((const uint8_t *)conf, sizeof conf - 1, "0.3"));
        CHECK(!gk3w_entry_refs_dir((const uint8_t *)conf, sizeof conf - 1, "0.3.0-1"));
        CHECK(!gk3w_entry_refs_dir((const uint8_t *)gk3w_android_entry, strlen(gk3w_android_entry), "gk3boot.efi"));
    }
    {
        /* 反斜杠按斜杠、连续的斜杠算一个、不分大小写 */
        static const char a[] = "title x\ninitrd \\0123abcd\\ANDROID\\slot_a\\ramdisk.img\n";
        static const char b[] = "title x\nlinux //0123abcd///rescue//initrd\n";
        static const char v[] = "title x\nefi \\EFI\\gk3boot\\0.3.0\\gk3boot.efi\n";
        CHECK(gk3w_entry_refs_path((const uint8_t *)a, sizeof a - 1, "/0123abcd/android/"));
        CHECK(!gk3w_entry_refs_path((const uint8_t *)a, sizeof a - 1, "/0123abcd/rescue/"));
        CHECK(gk3w_entry_refs_path((const uint8_t *)b, sizeof b - 1, "/0123abcd/rescue/"));
        CHECK(!gk3w_entry_refs_path((const uint8_t *)b, sizeof b - 1, "/0123abcd/android/"));
        CHECK(!gk3w_entry_refs_path((const uint8_t *)a, sizeof a - 1, "/0123abcd/androidx/"));
        CHECK(gk3w_entry_refs_dir((const uint8_t *)v, sizeof v - 1, "0.3.0"));
        CHECK(!gk3w_entry_refs_path((const uint8_t *)"", 0, "/0123abcd/android/"));
        /* 相对路径、"/./"、"./" 开头 */
        CHECK(gk3w_entry_refs_path((const uint8_t *)"linux 0123abcd/android/x", strlen("linux 0123abcd/android/x"), "/0123abcd/android/"));
        CHECK(gk3w_entry_refs_path((const uint8_t *)"linux /0123abcd/./android/x", strlen("linux /0123abcd/./android/x"), "/0123abcd/android/"));
        CHECK(gk3w_entry_refs_path((const uint8_t *)"linux ./0123abcd/.//android/x", strlen("linux ./0123abcd/.//android/x"), "/0123abcd/android/"));
        CHECK(!gk3w_entry_refs_path((const uint8_t *)"linux /0123abcd/../android/x", strlen("linux /0123abcd/../android/x"), "/0123abcd/android/"));
        /* 拼不成路径的版本名：按引用了算 */
        {
            char longv[200];
            memset(longv, '9', sizeof longv - 1);
            longv[sizeof longv - 1] = 0;
            CHECK(gk3w_entry_refs_dir((const uint8_t *)"x", 1, longv) == 1);
        }
    }
}
#undef M1
#undef M2

/* 新布局写的文本（gk3-android.conf 与 boot.conf）：逐字节 */
static void test_esp_texts(void)
{
    static const char head[] = "# gaokun3: written once by the installer; Android does not change this file.\nselfheal=0\n";
    char want[256];
    CHECK(!strcmp(gk3w_android_entry, "title      Android\nsort-key   0gk3\nefi        /EFI/gk3boot/gk3boot.efi\n"));
    CHECK(strlen(gk3w_android_entry) == 71);
    snprintf(want, sizeof want, "%sautoboot=0\ndefault=gk3-android\n", head);
    CHECK(!strcmp(gk3w_boot_conf(1, 0), want) && strlen(want) == 119);
    snprintf(want, sizeof want, "%sautoboot=1\ndefault=gk3-android\n", head);
    CHECK(!strcmp(gk3w_boot_conf(0, 0), want) && strlen(want) == 119);
    snprintf(want, sizeof want, "%sautoboot=0\ndefault=windows-boot-manager\n", head);
    CHECK(!strcmp(gk3w_boot_conf(1, 1), want) && strlen(want) == 128);
    CHECK(gk3w_boot_conf(0, 1) == gk3w_boot_conf(1, 1));
    for (int o = 0; o < 2; o++)
        for (int d = 0; d < 2; d++)
            CHECK(gk3w_is_our_boot_conf((const uint8_t *)gk3w_boot_conf(o, d), strlen(gk3w_boot_conf(o, d))));
    /* 结尾的 LF 可以没有（用户在别的编辑器里改过）；default= 后面是空的就不是 */
    CHECK(gk3w_is_our_boot_conf((const uint8_t *)want, strlen(want) - 1));
    CHECK(!gk3w_is_our_boot_conf((const uint8_t *)want, strlen(want) - 21));
    CHECK(!gk3w_is_our_boot_conf((const uint8_t *)"timeout=3\n", 10));
    CHECK(gk3w_is_our_loader_conf((const uint8_t *)"timeout 5\nconsole-mode keep\neditor no\ndefault *-android-b.conf\n", 63));
    CHECK(!gk3w_is_our_loader_conf((const uint8_t *)"timeout 3\n", 10));
}

/* 拼一段版本资源：每个 key 后面补 pad 个 0 字节再接值 */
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

static void test_windows_boot_manager(void)
{
    static uint8_t b[512];
    size_t n;
    memset(b, 0x5a, sizeof b);
    n = 16 + put_vs(b + 16, "CompanyName", "Microsoft Corporation", 0);
    n += put_vs(b + n, "FileDescription", "Boot Manager", 2);
    CHECK(gk3w_is_windows_boot_manager(b, n));
    CHECK(!gk3w_is_windows_boot_manager(b, n - 2));                 /* 值的结尾 NUL 被截掉 */
    memset(b, 0x5a, sizeof b);
    n = put_vs(b, "CompanyName", "Microsoft Corporation", 2);
    n += put_vs(b + n, "FileDescription", "Windows Boot Manager", 0);   /* 不是 bootmgfw 的描述 */
    CHECK(!gk3w_is_windows_boot_manager(b, n));
    memset(b, 0x5a, sizeof b);
    n = put_vs(b, "CompanyName", "Someone Else", 0);
    n += put_vs(b + n, "FileDescription", "Boot Manager", 0);
    CHECK(!gk3w_is_windows_boot_manager(b, n));
    memset(b, 0x5a, sizeof b);
    n = put_vs(b, "CompanyName", "Microsoft Corporation", 4);         /* 补 4 个字节不是合法的对齐 */
    n += put_vs(b + n, "FileDescription", "Boot Manager", 0);
    CHECK(!gk3w_is_windows_boot_manager(b, n));
    CHECK(!gk3w_is_windows_boot_manager(b, 0));
    {
        static const char sd[] = "xx#### LoaderInfo: systemd-boot 257.13-1~deb13u1 ####yy";
        CHECK(gk3w_is_systemd_boot((const uint8_t *)sd, sizeof sd - 1));
        CHECK(!gk3w_is_systemd_boot((const uint8_t *)sd, 30));       /* 标记被截断 */
        CHECK(!gk3w_is_systemd_boot((const uint8_t *)"#### LoaderInfo: systemd-stub 257 ####", 38));
    }
}

static void test_fallback_decide(void)
{
    /* 假文件：W = Windows 启动管理器（当前版本），W0 = 较旧的 Windows 启动管理器，SD = 随带的 systemd-boot，
     * SD2 = 另一版 systemd-boot，V = 随带的 Visor，V2 = 另一版 Visor，G = 别的系统的引导程序（GRUB） */
    static uint8_t W[256], W0[256], SD[64], SD2[64], V[48], V2[48], G[32];
    size_t n;
    memset(W, 1, sizeof W);
    n = put_vs(W, "CompanyName", "Microsoft Corporation", 0);
    put_vs(W + n, "FileDescription", "Boot Manager", 2);
    memcpy(W0, W, sizeof W);
    W0[255] = 2;
    memset(SD, 3, sizeof SD);
    memcpy(SD + 4, "#### LoaderInfo: systemd-boot 257 ####", 38);
    memcpy(SD2, SD, sizeof SD);
    SD2[63] = 4;
    memset(V, 7, sizeof V);
    memcpy(V + 8, "VISORFT1{\"v\":1}", 15);
    memcpy(V2, V, sizeof V);
    V2[47] = 8;
    memset(G, 5, sizeof G);
    CHECK(gk3w_is_visor(V, sizeof V) && gk3w_is_visor(V2, sizeof V2) && !gk3w_is_visor(SD, sizeof SD) && !gk3w_is_visor(V, 16));
    CHECK(!gk3w_is_systemd_boot(V, sizeof V));
#define FB(c, w, b) gk3w_fallback_decide(c, (c) ? sizeof(c) : 0, w, (w) ? sizeof(w) : 0, b, (b) ? sizeof(b) : 0)
    static const uint8_t *const N = NULL;
    /* 正常装过：回落路径是 systemd-boot */
    CHECK(FB(SD, W, W) == GK3W_FB_USE_W);           /* 备份是装机那天的 Windows */
    CHECK(FB(SD, W, W0) == GK3W_FB_USE_W);          /* Windows 之后更新过：用当前的，不用旧拷贝 */
    CHECK(FB(SD, N, W0) == GK3W_FB_USE_BAK);        /* 没有 bootmgfw.efi：用备份 */
    CHECK(FB(SD, W, G) == GK3W_FB_RESTORE_ORIGINAL);/* 装之前是 GRUB：换回它 */
    CHECK(FB(SD, N, G) == GK3W_FB_RESTORE_ORIGINAL);
    CHECK(FB(SD, W, N) == GK3W_FB_USE_W);           /* 装之前那里没有文件 */
    CHECK(FB(SD, N, N) == GK3W_FB_NO_WINDOWS);
    CHECK(FB(SD, W, SD2) == GK3W_FB_USE_W);         /* 备份是我们早先的 systemd-boot：当作没有 */
    CHECK(FB(SD, N, SD2) == GK3W_FB_NO_WINDOWS);
    /* 装完之后别的系统换了回落路径 */
    CHECK(FB(G, W, W) == GK3W_FB_LEAVE_OTHER);
    CHECK(FB(G, W, SD2) == GK3W_FB_LEAVE_OTHER);
    CHECK(FB(G, W, N) == GK3W_FB_UNTOUCHED);         /* 没有备份：我们没动过回落路径 */
    CHECK(FB(G, N, N) == GK3W_FB_UNTOUCHED);
    /* apply 留了备份、还没写回落路径就中断：cur 就是备份 */
    CHECK(FB(G, W, G) == GK3W_FB_RESTORE_ORIGINAL); /* 内容相同，调用方不会再写 */
    CHECK(FB(W, W, W) == GK3W_FB_USE_W);
    /* 重跑：第 1 步已经做完 */
    CHECK(FB(W, W, W0) == GK3W_FB_USE_W);           /* 已是 W，调用方不会再写 */
    CHECK(FB(W, W, N) == GK3W_FB_UNTOUCHED);        /* 备份也删了 */
    CHECK(FB(W0, W, N) == GK3W_FB_UNTOUCHED);       /* 旧的 Windows 启动管理器：不是我们放的，不动 */
    /* 回落路径不存在 */
    CHECK(FB(N, W, N) == GK3W_FB_USE_W);            /* 放回 Windows 启动管理器（同 PS1） */
    CHECK(FB(N, W, SD2) == GK3W_FB_USE_W);
    CHECK(FB(N, W, W0) == GK3W_FB_USE_W);
    CHECK(FB(N, W, G) == GK3W_FB_RESTORE_ORIGINAL);
    CHECK(FB(N, N, N) == GK3W_FB_UNTOUCHED);
    /* Visor 与 systemd-boot 同样算我们装的启动管理器 */
    CHECK(FB(V, W, W) == GK3W_FB_USE_W);
    CHECK(FB(V2, W, W0) == GK3W_FB_USE_W);
    CHECK(FB(V, N, W0) == GK3W_FB_USE_BAK);
    CHECK(FB(V, W, G) == GK3W_FB_RESTORE_ORIGINAL);
    CHECK(FB(V, W, N) == GK3W_FB_USE_W);
    CHECK(FB(V, N, N) == GK3W_FB_NO_WINDOWS);
    CHECK(FB(SD, W, V) == GK3W_FB_USE_W);           /* Visor 的备份也当作没有 */
    CHECK(FB(V, N, SD2) == GK3W_FB_NO_WINDOWS);
    CHECK(FB(G, W, V) == GK3W_FB_LEAVE_OTHER);
    CHECK(FB(G, W, SD) == GK3W_FB_LEAVE_OTHER);
#undef FB
    /* 备份删了丢不丢 */
#define DIS(b, w) gk3w_fallback_bak_disposable(b, (b) ? sizeof(b) : 0, w, (w) ? sizeof(w) : 0)
    CHECK(DIS(SD2, N) && DIS(W, W) && DIS(W0, W) && DIS(N, N) && DIS(V, N) && DIS(V2, W));
    CHECK(!DIS(W0, N) && !DIS(G, W) && !DIS(G, N));
#undef DIS
    /* 换上 Visor 之前怎么留原件（f = ESP 上有别的系统的启动条目或 UKI） */
#define BK(c, w, b, f)                                                                                                    \
    gk3w_install_backup_decide(c, (c) ? sizeof(c) : 0, w, (w) ? sizeof(w) : 0, b, (b) ? sizeof(b) : 0, V, sizeof V, SD, \
                               sizeof SD, f)
    for (int f = 0; f < 2; f++) {
        CHECK(BK(N, W, N, f) == GK3W_BK_NONE);
        CHECK(BK(W, W, N, f) == GK3W_BK_SAVE && BK(G, W, N, f) == GK3W_BK_SAVE);
        CHECK(BK(SD, W, N, f) == GK3W_BK_NONE);     /* 随带的那一份 systemd-boot：我们装的 */
        CHECK(BK(V, W, N, f) == GK3W_BK_NONE && BK(V2, W, N, f) == GK3W_BK_NONE);   /* Visor 算我们的 */
        CHECK(BK(SD, W, W, f) == GK3W_BK_NONE && BK(V2, W, G, f) == GK3W_BK_NONE);
        CHECK(BK(G, W, G, f) == GK3W_BK_NONE);      /* 备份就是它 */
        CHECK(BK(W0, W, G, f) == GK3W_BK_NONE && BK(W, W, G, f) == GK3W_BK_NONE);   /* 现在是 Windows：覆盖不丢 */
        CHECK(BK(G, W, W, f) == GK3W_BK_REPLACE && BK(G, W, SD2, f) == GK3W_BK_REPLACE && BK(G, N, SD2, f) == GK3W_BK_REPLACE);
        CHECK(BK(G, W, V2, f) == GK3W_BK_REPLACE);  /* Visor 的备份删了不丢 */
        CHECK(BK(G, N, W0, f) == GK3W_BK_CONFLICT); /* 备份是 Windows 但 bootmgfw.efi 不在：备份是唯一的一份 */
    }
    /* 与随带的那一份字节不同的 systemd-boot：没有别的系统时是我们早先装的，覆盖不留；有别的系统时
     * 是用户的发行版装的，按别的引导程序处理 —— 没有备份就留，已有可丢弃的备份就换掉，已有别人的原件就拒绝 */
    CHECK(BK(SD2, W, N, 0) == GK3W_BK_NONE && BK(SD2, W, W, 0) == GK3W_BK_NONE && BK(SD2, W, G, 0) == GK3W_BK_NONE);
    CHECK(BK(SD2, W, N, 1) == GK3W_BK_SAVE);
    CHECK(BK(SD2, W, W, 1) == GK3W_BK_REPLACE && BK(SD2, W, SD, 1) == GK3W_BK_REPLACE && BK(SD2, W, V, 1) == GK3W_BK_REPLACE);
    CHECK(BK(SD2, W, G, 1) == GK3W_BK_CONFLICT && BK(SD2, N, W0, 1) == GK3W_BK_CONFLICT);
    CHECK(BK(SD2, W, SD2, 1) == GK3W_BK_NONE);      /* 备份就是它 */
    {
        static uint8_t G2[32];
        memset(G2, 6, sizeof G2);
        CHECK(BK(G2, W, G, 0) == GK3W_BK_CONFLICT); /* 两份不同的别的引导程序 */
        /* 回落路径上已经是要装的这一份、只是没有 Visor 的标记：重新安装不能拿它换掉原件的备份 */
        CHECK(gk3w_install_backup_decide(G2, sizeof G2, W, sizeof W, W, sizeof W, G2, sizeof G2, SD, sizeof SD, 0) == GK3W_BK_NONE);
        CHECK(gk3w_install_backup_decide(G2, sizeof G2, W, sizeof W, G, sizeof G, G2, sizeof G2, SD, sizeof SD, 1) == GK3W_BK_NONE);
        /* 没有随带的 systemd-boot 可比：有别的系统时任何 systemd-boot 都按用户的处理 */
        CHECK(gk3w_install_backup_decide(SD, sizeof SD, W, sizeof W, NULL, 0, V, sizeof V, NULL, 0, 1) == GK3W_BK_SAVE);
        /* 与随带的那一份字节相同就是我们装的（不看标记） */
        CHECK(gk3w_install_backup_decide(G2, sizeof G2, W, sizeof W, W, sizeof W, V, sizeof V, G2, sizeof G2, 1) == GK3W_BK_NONE);
    }
#undef BK
    /* 卸载时 EFI/visor/。第二个参数：boot.conf 在而且是我们写的；第三个：有 boot.conf.before-gaokun3 */
    CHECK(gk3w_visor_uninstall_decide(0, 1, 0) == GK3W_VISOR_REMOVE_ALL);
    CHECK(gk3w_visor_uninstall_decide(0, 1, 1) == GK3W_VISOR_REMOVE_ASSETS);   /* 装之前的 boot.conf 换回，不整个删 */
    CHECK(gk3w_visor_uninstall_decide(0, 0, 0) == GK3W_VISOR_REMOVE_ASSETS && gk3w_visor_uninstall_decide(0, 0, 1) == GK3W_VISOR_REMOVE_ASSETS);
    /* 有 foreign、回落路径上的 Visor 留着：我们的 boot.conf 与资源都留着，不是我们的才换回 */
    CHECK(gk3w_visor_uninstall_decide(1, 1, 0) == GK3W_VISOR_KEEP && gk3w_visor_uninstall_decide(1, 1, 1) == GK3W_VISOR_KEEP);
    CHECK(gk3w_visor_uninstall_decide(1, 0, 0) == GK3W_VISOR_KEEP && gk3w_visor_uninstall_decide(1, 0, 1) == GK3W_VISOR_RESTORE_CONF);
    CHECK(gk3w_is_our_boot_conf((const uint8_t *)gk3w_boot_conf(1, 1), strlen(gk3w_boot_conf(1, 1))) &&
          !gk3w_is_our_boot_conf((const uint8_t *)"timeout=3\n", 10));
}

static void test_content_kind(void)
{
    static uint8_t b[8192];
    memset(b, 0, sizeof b);
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_EMPTY);
    memcpy(b + 3, "NTFS    ", 8);
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_NTFS);
    memcpy(b + 3, "-FVE-FS-", 8);
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_BITLOCKER);
    memcpy(b + 3, "EXFAT   ", 8);
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_EXFAT);
    memset(b, 0, sizeof b);
    memcpy(b + 82, "FAT32   ", 8);
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_FAT);
    memset(b, 0, sizeof b);
    memcpy(b + 54, "FAT16   ", 8);
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_FAT);
    memset(b, 0, sizeof b);
    memcpy(b, "ANDROID!", 8);
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_ANDROID_BOOT);
    memset(b, 0, sizeof b);
    b[1080] = 0x53;
    b[1081] = 0xEF;
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_EXT4);
    CHECK(gk3w_content_kind_of(b, 1081) == GK3W_KIND_UNKNOWN);
    memset(b, 0, sizeof b);
    b[4096] = 0x67, b[4097] = 0x44, b[4098] = 0x6c, b[4099] = 0x61;
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_LP);
    b[4099] = 0;
    CHECK(gk3w_content_kind_of(b, sizeof b) == GK3W_KIND_UNKNOWN);
    CHECK(!strcmp(gk3w_content_kind_name(GK3W_KIND_LP), "lp") && !strcmp(gk3w_content_kind_name((gk3w_content_kind)99), "unknown"));
}

static void test_blkey(void)
{
    char out[GK3W_BLKEY_TEXT];
    static const char *const ok = "135795-000000-720885-111111-222222-333333-444444-555555";
    CHECK(gk3w_blkey_normalize(ok, out) == 0);
    CHECK(!strcmp(out, ok));
    /* 空格、连字符、不分组都可以 */
    CHECK(gk3w_blkey_normalize("135795000000720885111111222222333333444444555555", out) == 0 && !strcmp(out, ok));
    CHECK(gk3w_blkey_normalize(" 135795 000000 720885 111111-222222-333333-444444-555555 ", out) == 0 && !strcmp(out, ok));
    /* 位数不对、别的字符 */
    CHECK(gk3w_blkey_normalize("135795-000000-720885-111111-222222-333333-444444-55555", out) == -1 && !out[0]);
    CHECK(gk3w_blkey_normalize("135795-000000-720885-111111-222222-333333-444444-5555555", out) == -1);
    CHECK(gk3w_blkey_normalize("135795-000000-720885-111111-222222-333333-444444-55555a", out) == -1);
    CHECK(gk3w_blkey_normalize("135795_000000-720885-111111-222222-333333-444444-555555", out) == -1);
    CHECK(gk3w_blkey_normalize("", out) == -1);
    /* 校验：第 3 组不是 11 的倍数；第 8 组 720896 = 11 × 65536 超出 16 位 */
    CHECK(gk3w_blkey_normalize("135795-000000-720886-111111-222222-333333-444444-555555", out) == 3 && !out[0]);
    CHECK(gk3w_blkey_normalize("135795-000000-720885-111111-222222-333333-444444-720896", out) == 8);
    /* 比较：分组写法不同算同一个；格式不对的算不同 */
    CHECK(gk3w_blkey_equal(ok, "135795 000000 720885 111111 222222 333333 444444 555555"));
    CHECK(!gk3w_blkey_equal(ok, "135795-000000-720885-111111-222222-333333-444444-000000"));
    CHECK(!gk3w_blkey_equal("x", "x"));
}

static void test_bl_state(void)
{
    CHECK(gk3w_bl_state(-1, -1, -1) == GK3W_BL_STATE_UNREADABLE);
    CHECK(gk3w_bl_state(-1, -1, 1) == GK3W_BL_STATE_ON);
    CHECK(gk3w_bl_state(-1, -1, 0) == GK3W_BL_STATE_OFF);
    CHECK(gk3w_bl_state(0, 0, -1) == GK3W_BL_STATE_OFF);
    CHECK(gk3w_bl_state(0, 1, -1) == GK3W_BL_STATE_SUSPENDED);
    for (int c = 2; c <= 5; c++) {
        CHECK(gk3w_bl_state(0, c, -1) == GK3W_BL_STATE_CONVERTING);
        CHECK(gk3w_bl_state(1, c, -1) == GK3W_BL_STATE_CONVERTING);
    }
    /* 保护关着、转换状态读不到：有签名就不能排除正在加密 */
    CHECK(gk3w_bl_state(0, -1, 1) == GK3W_BL_STATE_UNKNOWN);
    CHECK(gk3w_bl_state(0, -1, 0) == GK3W_BL_STATE_OFF);
    CHECK(gk3w_bl_state(1, 1, -1) == GK3W_BL_STATE_ON);
    CHECK(gk3w_bl_state(1, -1, -1) == GK3W_BL_STATE_ON);
    CHECK(gk3w_bl_state(2, 1, -1) == GK3W_BL_STATE_UNKNOWN);
}

static void test_mft_free_runs(void)
{
    uint8_t bm[8];
    gk3w_mft_run *r = NULL;
    size_t n = 0;
    /* 簇 0–3 占用、4–19 空（16）、20 占用、21–24 空（4）、25–63 占用 */
    memset(bm, 0xff, sizeof bm);
    for (int i = 4; i < 20; i++)
        bm[i >> 3] &= (uint8_t)~(1u << (i & 7));
    for (int i = 21; i < 25; i++)
        bm[i >> 3] &= (uint8_t)~(1u << (i & 7));
    CHECK(!gk3w_mft_free_runs(bm, 1000, 64, 1064, 8, &r, &n));
    CHECK(n == 1 && r[0].start == 1004 && r[0].len == 16);
    free(r);
    CHECK(!gk3w_mft_free_runs(bm, 1000, 64, 1064, 4, &r, &n));
    CHECK(n == 2 && r[1].start == 1021 && r[1].len == 4);
    free(r);
    /* limit 截断：只看 limit 以下 */
    CHECK(!gk3w_mft_free_runs(bm, 1000, 64, 1010, 4, &r, &n));
    CHECK(n == 1 && r[0].start == 1004 && r[0].len == 6);
    free(r);
}

static void test_mft_split(void)
{
    gk3w_mft_ext ext[] = {{0, 0, 1000, 10}, {0, 10, 2000, 300}, {1, 0, 3000, 5}};
    gk3w_mft_seg *s = NULL;
    size_t n = 0, cap = 0;
    int64_t fixed = 0;
    CHECK(!gk3w_mft_split(ext, 3, 16, 100, &s, &n, &cap, &fixed));
    /* $DATA 的 VCN 0–15 留在原处（跨两个片段）；$BITMAP 不受影响 */
    CHECK(fixed == 2006);
    CHECK(n == 4);
    CHECK(s[0].stream == 0 && s[0].vcn == 16 && s[0].lcn == 2006 && s[0].count == 100);
    CHECK(s[2].vcn == 216 && s[2].count == 94);
    CHECK(s[3].stream == 1 && s[3].vcn == 0 && s[3].lcn == 3000 && s[3].count == 5);
    free(s);
}

/* 规划结果的通用性质：放在分到的空隙里、在源的下方、距离对齐；同一空隙里没有重叠 */
static int plan_ok(const gk3w_mft_seg *s, size_t n, const gk3w_mft_run *r, int64_t align)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i].gap < 0)
            continue;
        if (s[i].target < r[s[i].gap].start || s[i].target + s[i].count > r[s[i].gap].start + r[s[i].gap].len)
            return 0;
        if (s[i].target + s[i].count > s[i].lcn || (s[i].lcn - s[i].target) % align)
            return 0;
        for (size_t j = 0; j < n; j++)
            if (j != i && s[j].gap >= 0 && s[i].target < s[j].target + s[j].count && s[j].target < s[i].target + s[i].count)
                return 0;
    }
    return 1;
}

static void test_mft_plan(void)
{
    gk3w_mft_ext one = {0, 0, 5000, 404};
    gk3w_mft_run big[] = {{100, 1000}};
    gk3w_mft_seg *s = NULL;
    size_t n = 0, cap = 0;
    int64_t fixed = 0, total = 0;
    gk3w_mft_result res;

    /* 一个片段、一大块空隙：开头 4 个簇留下，其余从空隙底部按 VCN 首尾相接（挪完仍是连续的一段） */
    CHECK(!gk3w_mft_split(&one, 1, 4, 100, &s, &n, &cap, &fixed));
    CHECK(!gk3w_mft_plan(&s, &n, &cap, big, 1, 8, 4));
    CHECK(plan_ok(s, n, big, 4));
    for (size_t i = 0; i < n; i++) {
        CHECK(s[i].gap == 0);
        for (size_t j = 0; j < n; j++)
            if (s[j].vcn == s[i].vcn + s[i].count)
                CHECK(s[j].target == s[i].target + s[i].count);
    }
    gk3w_mft_summary(s, n, 0, fixed, &res);
    CHECK(res.moved == 400 && res.steps == 4 && res.unplaced == 0);
    CHECK(res.end == 5004);   /* 留在原处的开头 */
    free(s);

    /* 两块小空隙：放不下整段时拆开；总量不变 */
    {
        gk3w_mft_ext e = {1, 0, 5000, 300};
        gk3w_mft_run small[] = {{100, 150}, {400, 300}};
        s = NULL;
        n = cap = 0;
        fixed = 0;
        CHECK(!gk3w_mft_split(&e, 1, 4, 100, &s, &n, &cap, &fixed));
        CHECK(fixed == 0);
        CHECK(!gk3w_mft_plan(&s, &n, &cap, small, 2, 8, 4));
        CHECK(plan_ok(s, n, small, 4));
        for (size_t i = 0; i < n; i++) {
            CHECK(s[i].gap >= 0);
            total += s[i].count;
        }
        CHECK(total == 300);
        gk3w_mft_summary(s, n, 0, fixed, &res);
        CHECK(res.moved == 300 && res.unplaced == 0 && res.end <= 700);
        free(s);
    }

    /* 没有空隙：什么都不挪，也不算放不下（只有一段时它就是末尾） */
    {
        gk3w_mft_ext e = {1, 0, 50, 20};
        s = NULL;
        n = cap = 0;
        fixed = 0;
        CHECK(!gk3w_mft_split(&e, 1, 4, 100, &s, &n, &cap, &fixed));
        CHECK(!gk3w_mft_plan(&s, &n, &cap, NULL, 0, 8, 4));
        gk3w_mft_summary(s, n, 0, fixed, &res);
        CHECK(res.moved == 0 && res.steps == 0 && res.end == 70);
        free(s);
    }
}

static void test_mft_summary(void)
{
    gk3w_mft_seg s[] = {
        {0, 10, 900, 50, 0, 100, GK3W_SEG_TODO},     /* 计划挪到 100–150 */
        {0, 60, 120, 10, -1, 0, GK3W_SEG_TODO},      /* 本来就在前部、下面没有空隙：不算放不下 */
        {1, 0, 1000, 20, -1, 0, GK3W_SEG_TODO},      /* 在挪好的部分上方、放不下 */
        {0, 70, 2000, 5, 1, 300, GK3W_SEG_TODO},     /* 执行时分到了空隙却没挪成 */
    };
    gk3w_mft_result r;
    gk3w_mft_summary(s, 4, 0, 0, &r);
    CHECK(r.moved == 55 && r.steps == 2);
    CHECK(r.unplaced == 20 && r.end == 1020);
    /* 执行时：DONE 才算挪了；没挪成的不算放不下，但末尾照它算 */
    s[0].state = GK3W_SEG_DONE;
    gk3w_mft_summary(s, 4, 1, 0, &r);
    CHECK(r.moved == 50 && r.steps == 1);
    CHECK(r.unplaced == 20 && r.end == 2005);
}

/* 盘上的一块：读备份表头时自己核 CRC（libgk3core 只认 my_lba == 1 的主表头） */
static int hdr_crc_ok(const uint8_t *h)
{
    uint8_t t[92];
    memcpy(t, h, 92);
    memset(t + 16, 0, 4);
    return gk3_crc32(0, t, 92) == gk3_le32(h + 16);
}

static void test_gptw(void)
{
    enum { BS = 512 };
    static uint8_t pmbr[BS], hdr[BS], ent[GK3W_GPT_ENTRIES * GK3W_GPT_ENTRY_SIZE], bak[BS], save_hdr[BS], save_ent[sizeof ent];
    uint8_t dg[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}, t[16];
    uint64_t total = (64ull << 30) / BS, bel = 0;
    uint32_t idx[3] = {0};
    gk3_gpt g;
    gk3_gpt_part p;
    gk3w_gpt_new np[3];

    CHECK(gk3w_guid_parse("0FC63DAF-8483-4772-8E79-3D69D8477DE4", t) == 0);
    CHECK(t[0] == 0xAF && t[3] == 0x0F && t[4] == 0x83 && t[6] == 0x72 && t[8] == 0x8E && t[15] == 0xE4);
    CHECK(gk3w_guid_parse("0fc63daf-8483-4772-8e79-3d69d8477de4", t) == 0 && t[0] == 0xAF);
    CHECK(gk3w_guid_parse("0FC63DAF-8483-4772-8E79-3D69D8477DE", t) == -1);
    CHECK(gk3w_guid_parse("0FC63DAF+8483-4772-8E79-3D69D8477DE4", t) == -1);
    memset(t, 0xFF, 16);
    gk3w_guid_v4(t);
    CHECK(t[7] == 0x4F && t[8] == 0xBF);

    /* 新建：sgdisk -o 的同一种布局 */
    CHECK(gk3w_gpt_init(BS, total, dg, pmbr, hdr, ent) == GK3W_GPTW_OK);
    CHECK(pmbr[510] == 0x55 && pmbr[511] == 0xAA && pmbr[446 + 4] == 0xEE && gk3_le32(pmbr + 446 + 8) == 1);
    CHECK(gk3_le32(pmbr + 446 + 12) == (uint32_t)(total - 1));
    CHECK(gk3_gpt_parse_mem(hdr, BS, ent, sizeof ent, &g) == GK3_OK);
    CHECK(g.first_usable == 34 && g.last_usable == total - 34 && g.alt_lba == total - 1 && g.entries_lba == 2);
    CHECK(gk3_gpt_count(&g) == 0 && !memcmp(g.disk_guid, dg, 16));

    /* 加分区：序号依次 1、2，名字、类型、起止照填，CRC 重算后 libgk3core 认 */
    np[0] = (gk3w_gpt_new){"misc", {0}, {0}, 2048, 10239, 0};
    np[1] = (gk3w_gpt_new){"super", {0}, {0}, 10240, 20479, 0};
    gk3w_guid_parse("0FC63DAF-8483-4772-8E79-3D69D8477DE4", np[0].type);
    memcpy(np[1].type, np[0].type, 16);
    memset(np[0].uuid, 0xA1, 16);
    memset(np[1].uuid, 0xA2, 16);
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, np, 2, idx) == GK3W_GPTW_OK);
    CHECK(idx[0] == 1 && idx[1] == 2);
    CHECK(gk3_gpt_parse_mem(hdr, BS, ent, sizeof ent, &g) == GK3_OK && gk3_gpt_count(&g) == 2);
    CHECK(gk3_gpt_find(&g, "super", &p) == GK3_OK && p.index == 2 && p.first_lba == 10240 && p.last_lba == 20479);
    CHECK(p.part_guid[0] == 0xA2 && p.type_guid[0] == 0xAF && p.attrs == 0);

    /* 出错时什么都不改：重叠、越界、名字非 ASCII / 太长、类型为零 */
    memcpy(save_hdr, hdr, BS);
    memcpy(save_ent, ent, sizeof ent);
    np[2] = (gk3w_gpt_new){"x", {0}, {0}, 20000, 30000, 0};
    memcpy(np[2].type, np[0].type, 16);
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_OVERLAP);
    np[2].first = 30000, np[2].last = total - 33;
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_RANGE);
    np[2].first = 33, np[2].last = 100;
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_RANGE);
    np[2].first = 30000, np[2].last = 29999;
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_RANGE);
    np[2].first = 30000, np[2].last = 40000;
    np[2].name = "1234567890123456789012345678901234567";
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_EINVAL);
    np[2].name = "数据";
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_EINVAL);
    {
        gk3w_gpt_new two[2] = {np[2], np[2]};
        two[0].name = two[1].name = "a";
        two[1].first = 40000, two[1].last = 50000;
        CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, two, 2, idx) == GK3W_GPTW_OVERLAP);
    }
    CHECK(!memcmp(save_hdr, hdr, BS) && !memcmp(save_ent, ent, sizeof ent));

    /* 中间有空表项（删过分区）：新分区填最小的空号 */
    memset(ent, 0, GK3W_GPT_ENTRY_SIZE);   /* 删掉 1 号 */
    gk3_put_le32(hdr + 88, gk3_crc32(0, ent, sizeof ent));
    {
        uint8_t tmp[92];
        memcpy(tmp, hdr, 92);
        memset(tmp + 16, 0, 4);
        gk3_put_le32(hdr + 16, gk3_crc32(0, tmp, 92));
    }
    np[2].name = "userdata";
    np[2].first = 30000, np[2].last = 40000;
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_OK && idx[0] == 1);

    /* 删分区：表项清零、CRC 重算；没有这一项 / 序号越界不改 */
    {
        uint8_t h2[BS], e2[sizeof ent];
        memcpy(h2, hdr, BS);
        memcpy(e2, ent, sizeof ent);
        CHECK(gk3w_gpt_remove(h2, BS, e2, sizeof e2, 2) == GK3W_GPTW_OK);
        CHECK(gk3_gpt_parse_mem(h2, BS, e2, sizeof e2, &g) == GK3_OK && gk3_gpt_count(&g) == 1);
        CHECK(gk3_gpt_find(&g, "super", &p) == GK3_ENOENT && gk3_gpt_find(&g, "userdata", &p) == GK3_OK);
        memcpy(save_hdr, h2, BS);
        CHECK(gk3w_gpt_remove(h2, BS, e2, sizeof e2, 2) == GK3W_GPTW_RANGE);
        CHECK(gk3w_gpt_remove(h2, BS, e2, sizeof e2, 0) == GK3W_GPTW_RANGE);
        CHECK(gk3w_gpt_remove(h2, BS, e2, sizeof e2, 129) == GK3W_GPTW_RANGE);
        CHECK(!memcmp(save_hdr, h2, BS));
    }

    /* 原样抄一个表项（整盘清空保留安装器分区）：名字、GUID、属性都照旧，放进最小的空号 */
    {
        uint8_t h2[BS], e2[sizeof ent], raw[GK3W_GPT_ENTRY_SIZE];
        memcpy(h2, hdr, BS);
        memcpy(e2, ent, sizeof ent);
        memcpy(raw, ent + GK3W_GPT_ENTRY_SIZE, GK3W_GPT_ENTRY_SIZE);   /* 2 号 super */
        CHECK(gk3w_gpt_remove(h2, BS, e2, sizeof e2, 2) == GK3W_GPTW_OK);
        CHECK(gk3w_gpt_put_raw(h2, BS, e2, sizeof e2, raw, idx) == GK3W_GPTW_OK && idx[0] == 2);
        CHECK(!memcmp(h2, hdr, BS) && !memcmp(e2, ent, sizeof ent));
        /* 与现有分区重叠、越界、类型为空：不改 */
        CHECK(gk3w_gpt_put_raw(h2, BS, e2, sizeof e2, raw, idx) == GK3W_GPTW_OVERLAP);
        gk3_put_le64(raw + 40, total - 33);
        gk3_put_le64(raw + 32, total - 100);
        CHECK(gk3w_gpt_put_raw(h2, BS, e2, sizeof e2, raw, idx) == GK3W_GPTW_RANGE);
        memset(raw, 0, 16);
        CHECK(gk3w_gpt_put_raw(h2, BS, e2, sizeof e2, raw, idx) == GK3W_GPTW_EINVAL);
        CHECK(!memcmp(h2, hdr, BS) && !memcmp(e2, ent, sizeof ent));

        /* 改末尾（删掉安装器分区后扩 userdata）：只动末尾，不许重叠、越界、小于起点 */
        CHECK(gk3w_gpt_remove(h2, BS, e2, sizeof e2, 2) == GK3W_GPTW_OK);
        CHECK(gk3w_gpt_set_last(h2, BS, e2, sizeof e2, 1, 50000) == GK3W_GPTW_OK);
        CHECK(gk3_gpt_parse_mem(h2, BS, e2, sizeof e2, &g) == GK3_OK && gk3_gpt_find(&g, "userdata", &p) == GK3_OK);
        CHECK(p.first_lba == 30000 && p.last_lba == 50000 && p.part_guid[0] == np[2].uuid[0]);
        memcpy(save_hdr, h2, BS);
        CHECK(gk3w_gpt_set_last(h2, BS, e2, sizeof e2, 1, total - 33) == GK3W_GPTW_RANGE);
        CHECK(gk3w_gpt_set_last(h2, BS, e2, sizeof e2, 1, 29999) == GK3W_GPTW_RANGE);
        CHECK(gk3w_gpt_set_last(h2, BS, e2, sizeof e2, 2, 60000) == GK3W_GPTW_RANGE);
        np[0].first = 60000, np[0].last = 61000;
        CHECK(gk3w_gpt_add(h2, BS, e2, sizeof e2, np, 1, idx) == GK3W_GPTW_OK);
        memcpy(save_hdr, h2, BS);
        CHECK(gk3w_gpt_set_last(h2, BS, e2, sizeof e2, 1, 60000) == GK3W_GPTW_OVERLAP);
        CHECK(!memcmp(save_hdr, h2, BS));
        np[0].first = 2048, np[0].last = 10239;
    }

    /* 主表坏了不写 */
    hdr[20] ^= 1;   /* 表头的保留字段：CRC 对不上了 */
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_EINVAL);
    hdr[20] ^= 1;

    /* 备份表头：my / alt 对调，表项紧贴在它之前，CRC 对，其余与主表头相同 */
    CHECK(gk3w_gpt_make_backup(hdr, BS, bak, &bel) == GK3W_GPTW_OK);
    CHECK(bel == total - 33 && gk3_le64(bak + 72) == total - 33);
    CHECK(gk3_le64(bak + 24) == total - 1 && gk3_le64(bak + 32) == 1 && hdr_crc_ok(bak));
    CHECK(!memcmp(bak + 40, hdr + 40, 32) && !memcmp(bak + 80, hdr + 80, 12));

    /* 表满了 */
    CHECK(gk3w_gpt_init(BS, total, dg, pmbr, hdr, ent) == GK3W_GPTW_OK);
    for (uint32_t i = 0; i < GK3W_GPT_ENTRIES; i++) {
        np[2].name = "p";
        np[2].first = 2048 + (uint64_t)i * 2048, np[2].last = np[2].first + 2047;
        if (gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) != GK3W_GPTW_OK || idx[0] != i + 1)
            break;
    }
    np[2].first = 2048 + 200 * 2048, np[2].last = np[2].first + 2047;
    CHECK(gk3w_gpt_add(hdr, BS, ent, sizeof ent, &np[2], 1, idx) == GK3W_GPTW_FULL);

    /* 4Kn：表项 4 块，usable 从 6 起 */
    {
        static uint8_t p4[4096], h4[4096], b4[4096], e4[GK3W_GPT_ENTRIES * GK3W_GPT_ENTRY_SIZE];
        uint64_t t4 = (64ull << 30) / 4096;
        CHECK(gk3w_gpt_init(4096, t4, dg, p4, h4, e4) == GK3W_GPTW_OK);
        CHECK(gk3_gpt_parse_mem(h4, 4096, e4, sizeof e4, &g) == GK3_OK && g.first_usable == 6 && g.last_usable == t4 - 6);
        CHECK(gk3w_gpt_make_backup(h4, 4096, b4, &bel) == GK3W_GPTW_OK && bel == t4 - 5);
    }
    CHECK(gk3w_gpt_init(1024, total, dg, pmbr, hdr, ent) == GK3W_GPTW_EINVAL);
    CHECK(gk3w_gpt_init(BS, 60, dg, pmbr, hdr, ent) == GK3W_GPTW_EINVAL);
}

/* ── boot.img 的 second 段里的第二级（release.h 的 gk3w_s2_check、gk3w_s2_check_part），第一级的选槽求值（s1sel.h 的
 * gk3w_s1_eval）与修复引导之前的检查（release.h 的 gk3w_s1_check_disk） ── */

static void le16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8);
}

static void le32(uint8_t *p, uint32_t v)
{
    le16(p, v), le16(p + 2, v >> 16);
}

/* 一个最小的 ARM64 EFI 程序（MZ、e_lfanew 0x80、PE 头、machine 0xAA64、可选头 240 字节、magic 0x20B、subsystem 10），
 * 头后面接 tail（n 字节）。写进 b，返回长度 */
static size_t fake_pe(uint8_t *b, const void *tail, size_t n)
{
    memset(b, 0, 0x200);
    b[0] = 'M', b[1] = 'Z';
    le32(b + 0x3c, 0x80);
    memcpy(b + 0x80, "PE\0\0", 4);
    le16(b + 0x84, 0xAA64);
    le16(b + 0x84 + 16, 240);
    le16(b + 0x98, 0x20B);
    le16(b + 0x98 + 68, 10);
    memcpy(b + 0x200, tail, n);
    return 0x200 + n;
}

/* v2 的 boot.img（gk3w_boot_check 认的样子）：页 page，内核（MZ）、ramdisk、second（s，n 字节，n 为 0 时没有）、dtb。
 * 写进 img（够大、已清零），返回总长 */
static size_t fake_bootimg(uint8_t *img, uint32_t page, const uint8_t *s, size_t n)
{
    static const char cmd[] = "androidboot.hardware=gaokun3 console=tty0";
    const uint32_t ks = 5000, rs = 1500, ds = 100;
    size_t off = page;
    memcpy(img, "ANDROID!", 8);
    le32(img + 8, ks);
    le32(img + 16, rs);
    le32(img + 24, (uint32_t)n);
    le32(img + 36, page);
    le32(img + 40, 2);
    memcpy(img + 64, cmd, sizeof cmd);
    le32(img + 1644, 1660);
    le32(img + 1648, ds);
    memcpy(img + off, "MZ", 2);
    off += (ks + page - 1) / page * page;
    memset(img + off, 0x5a, rs);
    off += (rs + page - 1) / page * page;
    if (n)
        memcpy(img + off, s, n);
    off += (n + page - 1) / page * page;
    memcpy(img + off, "\xd0\x0d\xfe\xed", 4);
    return off + (ds + page - 1) / page * page;
}

/* 测试用的"盘"：一段内存，记下最后一次读的偏移与长度 */
typedef struct {
    const uint8_t *disk;
    uint64_t size, last_off;
    size_t last_len;
    int fail;
} memdisk;

static int memdisk_read(void *ctx, uint64_t off, void *buf, size_t len)
{
    memdisk *m = ctx;
    m->last_off = off, m->last_len = len;
    if (m->fail || off % 4096 || len % 4096 || ((uintptr_t)buf & 4095) || off + len > m->size)
        return -1;
    memcpy(buf, m->disk + off, len);
    return 0;
}

static void test_s2_check(void)
{
    static uint8_t img[2][64u << 10], disk[2u << 20], pe[4096];
    static const char mark[] = "xx gk3boot-second s1abi=2 0.5.0-1-gabc\0yy";
    char ver[GK3_S2_VER_MAX + 1];
    size_t n = fake_pe(pe, mark, sizeof mark), len;
    unsigned abi = 0;
    gk3w_boot bi;
    memdisk m = {disk, sizeof disk, 0, 0, 0};
    uint64_t base[2] = {4096, 1u << 20}, bytes[2] = {256u << 10, 1u << 20};

    /* 安装：要写的 boot.img 带第二级 */
    memset(&bi, 0, sizeof bi);
    bi.img = img[0];
    bi.len = fake_bootimg(img[0], 4096, pe, n);
    CHECK(gk3w_boot_check(&bi) == GK3W_BOOT_OK && bi.b.second_size == n);
    CHECK(gk3w_s2_check(&bi.b, bi.img + bi.b.second_off, ver, &abi) == NULL && !strcmp(ver, "0.5.0-1-gabc") && !abi);
    /* 没有 second 段（第二级放在 ESP 上之前的 ROM）：gk3w_boot_check 照样认，第二级不过 */
    memset(img[1], 0, sizeof img[1]);
    bi.img = img[1];
    bi.len = fake_bootimg(img[1], 4096, NULL, 0);
    CHECK(gk3w_boot_check(&bi) == GK3W_BOOT_OK);
    CHECK(gk3w_s2_check(&bi.b, bi.img + bi.b.second_off, ver, NULL) && !strcmp(gk3w_s2_check(&bi.b, NULL, ver, &abi), "empty") &&
          !ver[0] && !abi);
    /* second 段里不是第二级：不是 PE、x64 的 PE、没有标记（第二级放在 ESP 上时的 gk3boot.efi 只带 gk3.s1abi=）；超过
     * GK3_S2IMG_MAX 的不读 */
    {
        gk3_bootimg b = bi.b;
        uint8_t t[4096];
        static const char old[] = "gk3.s1abi=\0androidboot.gk3boot.s1\0gk3boot-0.4.0-rc.3";
        b.second_size = (uint32_t)n;
        memcpy(t, pe, n);
        t[0] = 'X';
        CHECK(!strcmp(gk3w_s2_check(&b, t, ver, &abi), "not-pe") && !abi);
        memcpy(t, pe, n);
        le16(t + 0x84, 0x8664);
        CHECK(!strcmp(gk3w_s2_check(&b, t, ver, &abi), "bad-pe") && !abi);
        b.second_size = (uint32_t)fake_pe(t, old, sizeof old);
        CHECK(!strcmp(gk3w_s2_check(&b, t, ver, &abi), "no-marker") && !abi);
        b.second_size = GK3_S2IMG_MAX + 1;
        CHECK(!strcmp(gk3w_s2_check(&b, NULL, ver, &abi), "too-large") && !abi);
    }
    /* 标记里的第一级 ABI：比这一版大的（s1abi=3、s1abi=10）是给更新的安装器的 ROM（newer-abi，abi= 为 N）；比这一版小的
     * （s1abi=1）与 s1abi=2 而版本串不合规的照旧是 no-marker；s1abi=2 合规的通过。N 后面要接空格，最多 9 位；同一段里有
     * 几处时取最大的；不是 PE 的照旧是 not-pe */
    {
        static const struct {
            const char *tail;
            size_t len;
            const char *why;        /* NULL = 通过 */
            unsigned abi;
        } c[] = {
            {"gk3boot-second s1abi=3 0.6.0", 0, "newer-abi", 3},
            {"gk3boot-second s1abi=10 1.0.0", 0, "newer-abi", 10},
            {"gk3boot-second s1abi=1 0.3.0", 0, "no-marker", 0},
            {"gk3boot-second s1abi=2 0.5.0", 0, NULL, 0},
            {"gk3boot-second s1abi=2 bad/ver", 0, "no-marker", 0},
            {"gk3boot-second s1abi=3", 0, "no-marker", 0},
            {"gk3boot-second s1abi=3\0 0.6.0", 30, "no-marker", 0},
            {"gk3boot-second s1abi=3x 0.6.0", 0, "no-marker", 0},
            {"gk3boot-second s1abi= 0.6.0", 0, "no-marker", 0},
            {"gk3boot-second s1abi=1234567890 0.6.0", 0, "no-marker", 0},
            {"gk3boot-second s1abi=003 0.6.0", 0, "newer-abi", 3},
            {"gk3boot-second s1abi=3 0.6.0\0gk3boot-second s1abi=5 0.7.0", 57, "newer-abi", 5},
            {"gk3boot-second s1abi=1 0.3.0\0gk3boot-second s1abi=4 0.7.0", 57, "newer-abi", 4},
        };
        for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
            gk3_bootimg b = bi.b;
            uint8_t t[4096];
            size_t tl = c[i].len ? c[i].len : strlen(c[i].tail) + 1;
            const char *why;
            b.second_size = (uint32_t)fake_pe(t, c[i].tail, tl);
            abi = 99;
            why = gk3w_s2_check(&b, t, ver, &abi);
            if (c[i].why ? !(why && !strcmp(why, c[i].why) && abi == c[i].abi) : !(!why && !abi)) {
                g_run++, g_fail++;
                fprintf(stderr, "%s:%d: FAIL: second stage marker case %zu: %s abi %u\n", __FILE__, __LINE__, i, why ? why : "ok", abi);
            } else {
                g_run++;
            }
        }
        /* 不是 PE 的：标记再新也是 not-pe */
        {
            gk3_bootimg b = bi.b;
            uint8_t t[4096];
            b.second_size = (uint32_t)fake_pe(t, "gk3boot-second s1abi=3 0.6.0", 29);
            t[0] = 'X';
            CHECK(!strcmp(gk3w_s2_check(&b, t, ver, &abi), "not-pe") && !abi);
        }
    }

    /* 盘上：boot_a 是没有第二级的镜像，boot_b 带第二级（页 2 KiB：second 段的起点不按 4096 对齐，读的时候向下取整） */
    memset(img[0], 0, sizeof img[0]);
    len = fake_bootimg(img[0], 2048, pe, n);
    memcpy(disk + base[1], img[0], len);
    memset(img[1], 0, sizeof img[1]);
    len = fake_bootimg(img[1], 4096, NULL, 0);
    memcpy(disk + base[0], img[1], len);
    CHECK(!strcmp(gk3w_s2_check_part(memdisk_read, &m, base[0], bytes[0], ver, &abi), "empty") && !abi);
    CHECK(gk3w_s2_check_part(memdisk_read, &m, base[1], bytes[1], ver, &abi) == NULL && !strcmp(ver, "0.5.0-1-gabc") && !abi);
    CHECK(m.last_off == base[1] + 8192 && m.last_len == 4096);   /* second 段从 10240 起 */
    /* 分区比镜像小（头里的各段超出分区）、分区是空的：header；读不了：read */
    CHECK(!strcmp(gk3w_s2_check_part(memdisk_read, &m, base[1], 8192, ver, NULL), "header"));
    CHECK(!strcmp(gk3w_s2_check_part(memdisk_read, &m, 512u << 10, 4096, ver, NULL), "header"));
    m.fail = 1;
    CHECK(!strcmp(gk3w_s2_check_part(memdisk_read, &m, base[1], bytes[1], ver, NULL), "read"));
    m.fail = 0;
}

/* misc 的前 64 KiB：BCAB 按安装器初始化（slot 是装进去的槽：15/6/未成功，另一槽 0/0；slot 为 -1 时 BCAB 全零、无效），
 * last_slot 不为 0 时另有一份有效的 GK3 记录，merge 不为 0 时另有虚拟 A/B 的消息 */
static void fake_misc(uint8_t *m, int slot, uint8_t last_slot, uint8_t merge)
{
    memset(m, 0, GK3_MISC_READ_SIZE);
    if (slot >= 0)
        gk3_bcab_init_install(m + GK3_MISC_BCAB_OFF, (unsigned)slot);
    if (last_slot) {
        gk3_rec_init(m + GK3_MISC_GK3_OFF);
        gk3_rec_set_last_slot(m + GK3_MISC_GK3_OFF, last_slot);
        gk3_rec_seal(m + GK3_MISC_GK3_OFF);
    }
    if (merge) {
        m[GK3_MISC_SYSTEM_OFF] = GK3_VAB_VERSION;
        le32(m + GK3_MISC_SYSTEM_OFF + 1, GK3_VAB_MAGIC);
        m[GK3_MISC_SYSTEM_OFF + 5] = merge;
    }
}

/* misc 里 BCAB 的一槽改成 priority / tries / successful，重算 CRC */
static void bcab_slot(uint8_t *m, unsigned slot, uint8_t priority, uint8_t tries, int successful)
{
    gk3_slot_info si;
    gk3_bcab_get_slot(m + GK3_MISC_BCAB_OFF, slot, &si);
    si.priority = priority, si.tries = tries, si.successful = successful;
    gk3_bcab_set_slot(m + GK3_MISC_BCAB_OFF, slot, &si);
    gk3_bcab_update_crc(m + GK3_MISC_BCAB_OFF);
}

/* 第一级的选槽求值（gk3w_s1_eval）：与第一级同一套规则 */
static void test_s1_eval(void)
{
    static uint8_t m[GK3_MISC_READ_SIZE];
    gk3w_s1_result r;
    static const int both[2] = {1, 1}, only_a[2] = {1, 0}, only_b[2] = {0, 1}, none[2] = {0, 0};

    /* 刚装好（_a 15/6/未成功，_b 0/0）：两槽都有第二级，启动 _a */
    fake_misc(m, 0, 0, 0);
    gk3w_s1_eval(m, both, &r);
    CHECK(r.kind == GK3_SEL_BOOT && r.slot == 0 && !r.marked && gk3w_s1_boots_android(&r));
    CHECK(!strcmp(gk3w_s1_kind_name(r.kind), "boot"));
    /* _a 没有第二级、_b 在 BCAB 里可启动：第一级把 _a 标为不可启动，启动 _b */
    bcab_slot(m, 1, 14, 0, 1);
    gk3w_s1_eval(m, only_b, &r);
    CHECK(r.kind == GK3_SEL_BOOT && r.slot == 1 && r.marked == 1 && gk3w_s1_boots_android(&r));
    /* _b 只有一次 tries（未成功）也算可启动 */
    bcab_slot(m, 1, 14, 1, 0);
    gk3w_s1_eval(m, only_b, &r);
    CHECK(r.kind == GK3_SEL_BOOT && r.slot == 1 && gk3w_s1_boots_android(&r));
    /* 刚装好的 BCAB、_a 没有第二级：标掉 _a 之后没有可启动的槽（noslot），从 _b 加载第二级只为执行端，Android 不启动 */
    fake_misc(m, 0, 0, 0);
    gk3w_s1_eval(m, only_b, &r);
    CHECK(r.kind == GK3_SEL_NOSLOT && r.slot == 1 && r.marked == 1 && !gk3w_s1_boots_android(&r));
    CHECK(!strcmp(gk3w_s1_kind_name(r.kind), "noslot"));
    /* ROM v1.0.0 → 新版的 OTA 下载中断：_a（旧镜像，没有第二级）已标成功，update_engine 开始下载时把目标槽 _b 标为不可启动
     * （priority 14、tries 0），_b 里却已是新镜像：同上，noslot */
    bcab_slot(m, 0, 15, 1, 1);
    bcab_slot(m, 1, 14, 0, 0);
    gk3w_s1_eval(m, only_b, &r);
    CHECK(r.kind == GK3_SEL_NOSLOT && r.slot == 1 && r.marked == 1 && !gk3w_s1_boots_android(&r));
    /* 同一份 BCAB，_a 带着第二级：启动 _a，不看 _b */
    gk3w_s1_eval(m, only_a, &r);
    CHECK(r.kind == GK3_SEL_BOOT && r.slot == 0 && !r.marked && gk3w_s1_boots_android(&r));
    /* 两槽都没有：两槽都标掉，走终止路径 */
    bcab_slot(m, 1, 14, 6, 0);
    gk3w_s1_eval(m, none, &r);
    CHECK(r.slot == -1 && r.marked == 3 && r.kind == GK3_SEL_NOSLOT && !gk3w_s1_boots_android(&r));
    /* 两槽本来就都不可启动：noslot，不标，从 active 槽（priority 高的 _b）加载第二级 */
    fake_misc(m, 0, 0, 0);
    bcab_slot(m, 0, 14, 0, 0);
    bcab_slot(m, 1, 15, 0, 0);
    gk3w_s1_eval(m, both, &r);
    CHECK(r.kind == GK3_SEL_NOSLOT && r.slot == 1 && !r.marked && !gk3w_s1_boots_android(&r));
    /* 合并中、active 槽（_a）不可启动：merging，不换到可启动的 _b，Android 不启动 */
    fake_misc(m, 0, 0, GK3_MERGE_MERGING);
    bcab_slot(m, 0, 15, 0, 0);
    bcab_slot(m, 1, 14, 0, 1);
    gk3w_s1_eval(m, both, &r);
    CHECK(r.kind == GK3_SEL_MERGING && r.slot == 0 && r.merge == GK3_MERGE_MERGING && !gk3w_s1_boots_android(&r));
    /* 没有在合并（snapshotted）：换到 _b */
    m[GK3_MISC_SYSTEM_OFF + 5] = GK3_MERGE_SNAPSHOTTED;
    gk3w_s1_eval(m, both, &r);
    CHECK(r.kind == GK3_SEL_BOOT && r.slot == 1 && gk3w_s1_boots_android(&r));
    /* BCAB 无效：不写，先看提示槽（没有记录时是 _a），没有第二级就启动另一槽 */
    fake_misc(m, -1, 0, 0);
    gk3w_s1_eval(m, both, &r);
    CHECK(r.kind == GK3_SEL_BCAB_INVALID && r.slot == 0 && r.hint == 0 && r.bcab_err != GK3_OK && gk3w_s1_boots_android(&r));
    gk3w_s1_eval(m, only_b, &r);
    CHECK(r.kind == GK3_SEL_BCAB_INVALID && r.slot == 1 && !r.marked && gk3w_s1_boots_android(&r));
    gk3w_s1_eval(m, none, &r);
    CHECK(r.kind == GK3_SEL_BCAB_INVALID && r.slot == -1 && !gk3w_s1_boots_android(&r));
    /* 提示槽取 GK3 记录里的 last_slot（2 = _b） */
    fake_misc(m, -1, 2, 0);
    gk3w_s1_eval(m, both, &r);
    CHECK(r.kind == GK3_SEL_BCAB_INVALID && r.hint == 1 && r.slot == 1);
    gk3w_s1_eval(m, only_a, &r);
    CHECK(r.slot == 0 && gk3w_s1_boots_android(&r));
}

/* gk3w_s1_check_disk 的日志：拼成一段，按 strstr 查 */
static char g_s1log[4096];
static void s1log(const char *fmt, ...)
{
    size_t n = strlen(g_s1log);
    va_list ap;
    va_start(ap, fmt);
    if (n + 2 < sizeof g_s1log)
        vsnprintf(g_s1log + n, sizeof g_s1log - n - 1, fmt, ap);
    va_end(ap);
    n = strlen(g_s1log);
    if (n + 1 < sizeof g_s1log)
        g_s1log[n] = '\n', g_s1log[n + 1] = 0;
}

/* stderr 接到临时文件（cap_begin），之后读回其中的 ERR 行（cap_end：去掉换行写进 err，没有时为空） */
static FILE *g_cap;
static int g_cap_saved = -1;
static int cap_begin(void)
{
    fflush(stderr);
    g_cap = tmpfile();
    g_cap_saved = dup(2);
    if (!g_cap || g_cap_saved < 0 || dup2(fileno(g_cap), 2) < 0) {
        if (g_cap)
            fclose(g_cap);
        if (g_cap_saved >= 0)
            close(g_cap_saved);
        g_cap = NULL, g_cap_saved = -1;
        return -1;
    }
    return 0;
}
static void cap_end(char *err, size_t cap)
{
    char line[512];
    err[0] = 0;
    fflush(stderr);
    dup2(g_cap_saved, 2);
    close(g_cap_saved);
    rewind(g_cap);
    while (fgets(line, sizeof line, g_cap))
        if (!strncmp(line, "ERR ", 4)) {
            line[strcspn(line, "\n")] = 0;
            snprintf(err, cap, "%s", line);
            break;
        }
    fclose(g_cap);
    g_cap = NULL, g_cap_saved = -1;
}

/* 跑 gk3w_s1_check_disk，ERR 行写进 err */
static int run_s1_check(memdisk *m, uint64_t misc_base, uint64_t misc_bytes, const uint64_t base[2], const uint64_t bytes[2],
                        gk3w_s1_check *out, char *err, size_t cap)
{
    int rc;
    err[0] = 0;
    g_s1log[0] = 0;
    if (cap_begin())
        return -2;
    rc = gk3w_s1_check_disk(memdisk_read, m, misc_base, misc_bytes, base, bytes, s1log, GK3W_TOUCHED_NO, out);
    cap_end(err, cap);
    return rc;
}

/* 安装时（apply、写入安装介质）的 ERR 行：要更新的安装器的是 bootimg-newer-gk3boot why=newer-abi abi=<N>，其余照旧是
 * bootimg-no-gk3boot why=<原因> */
static void test_s2_fail(void)
{
    char err[512];
    static const struct {
        const char *why;
        unsigned abi;
        gk3w_touched t;
        const char *want;
    } c[] = {
        {"newer-abi", 3, GK3W_TOUCHED_NO, "ERR code=bootimg-newer-gk3boot why=newer-abi abi=3 touched=no"},
        {"newer-abi", 10, GK3W_TOUCHED_NO, "ERR code=bootimg-newer-gk3boot why=newer-abi abi=10 touched=no"},
        {"no-marker", 0, GK3W_TOUCHED_NO, "ERR code=bootimg-no-gk3boot why=no-marker touched=no"},
        {"empty", 0, GK3W_TOUCHED_NO, "ERR code=bootimg-no-gk3boot why=empty touched=no"},
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        int rc;
        if (cap_begin()) {
            CHECK(!"cannot capture stderr");
            continue;
        }
        rc = gk3w_s2_fail(c[i].why, c[i].abi, c[i].t);
        cap_end(err, sizeof err);
        if (rc != -1 || strcmp(err, c[i].want)) {
            g_run++, g_fail++;
            fprintf(stderr, "%s:%d: FAIL: ERR of case %zu: '%s'\n", __FILE__, __LINE__, i, err);
        } else {
            g_run++;
        }
    }
}

/* 修复引导之前：换上第一级之后它会不会启动 Android（boot_a、boot_b 的第二级加上 misc 的 BCAB） */
static void test_s1_check_disk(void)
{
    static uint8_t img[2][64u << 10], disk[2u << 20], pe[4096];
    static const char mark[] = "xx gk3boot-second s1abi=2 0.5.0-1-gabc\0yy";
    const uint64_t base[2] = {4096, 1u << 20}, bytes[2] = {256u << 10, 1u << 20}, mb = 768u << 10;
    size_t n = fake_pe(pe, mark, sizeof mark), la, lb;
    memdisk m = {disk, sizeof disk, 0, 0, 0};
    gk3w_s1_check c;
    char err[512];
    uint8_t *misc = disk + mb;

    /* boot_a 是没有第二级的镜像，boot_b 带第二级；misc 是刚装好的（_a 15/6，_b 0/0） */
    memset(disk, 0, sizeof disk);
    la = fake_bootimg(img[0], 4096, NULL, 0);
    lb = fake_bootimg(img[1], 2048, pe, n);
    memcpy(disk + base[0], img[0], la);
    memcpy(disk + base[1], img[1], lb);
    fake_misc(misc, 0, 0, 0);
    /* 第一级标掉 _a 之后没有可启动的槽：拒绝，ERR 写明 sel=noslot */
    CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1);
    CHECK(!strcmp(c.why[0], "empty") && !c.why[1] && !strcmp(c.ver[1], "0.5.0-1-gabc") && !c.misc_why);
    CHECK(c.s1.kind == GK3_SEL_NOSLOT && c.s1.slot == 1 && c.s1.marked == 1);
    CHECK(!strcmp(err, "ERR code=boot-no-gk3boot boot_a=empty boot_b=ok sel=noslot touched=no"));
    CHECK(strstr(g_s1log, "boot_a: no gk3boot second stage for this first stage (empty)\n") &&
          strstr(g_s1log, "boot_b: gk3boot 0.5.0-1-gabc second stage\n"));
    CHECK(strstr(g_s1log, "misc: BCAB _a priority 15 tries 6 successful no, _b priority 0 tries 0 successful no; hint slot _a") != NULL);
    CHECK(strstr(g_s1log, "first stage: no slot is bootable in the BCAB after marking boot_a unbootable (no second stage): it would "
                          "load the second stage of boot_b only to run the executor") != NULL);
    /* _b 在 BCAB 里可启动：通过，第一级标掉 _a、启动 _b */
    bcab_slot(misc, 1, 14, 0, 1);
    CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == 0 && !err[0]);
    CHECK(c.s1.kind == GK3_SEL_BOOT && c.s1.slot == 1);
    CHECK(strstr(g_s1log, "first stage: boots Android from boot_b after marking boot_a unbootable (no second stage)\n") != NULL);
    /* 两槽都带：启动 _a，不标 */
    memcpy(disk + base[0], img[1], lb);
    CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == 0 && !err[0] && c.s1.slot == 0 && !c.s1.marked);
    CHECK(strstr(g_s1log, "first stage: boots Android from boot_a\n") != NULL);
    /* BCAB 无效：提示槽 _a 没有第二级，启动 _b（不写 BCAB） */
    memset(disk + base[0], 0, lb + 8192);
    memcpy(disk + base[0], img[0], la);
    memset(misc + GK3_MISC_BCAB_OFF, 0, GK3_MISC_BCAB_SIZE);
    CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == 0 && !err[0]);
    CHECK(c.s1.kind == GK3_SEL_BCAB_INVALID && c.s1.slot == 1);
    CHECK(strstr(g_s1log, "first stage: leaves the BCAB as it is and boots Android from boot_b (the hint slot has no second stage)") != NULL);
    /* 合并中、active 槽不可启动：拒绝，sel=merging */
    fake_misc(misc, 1, 0, GK3_MERGE_MERGING);
    bcab_slot(misc, 1, 15, 0, 0);
    bcab_slot(misc, 0, 14, 1, 1);
    memcpy(disk + base[0], img[1], lb);
    CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1);
    CHECK(!strcmp(err, "ERR code=boot-no-gk3boot boot_a=ok boot_b=ok sel=merging touched=no"));
    CHECK(strstr(g_s1log, "first stage: a virtual A/B merge is in progress and the active slot is not bootable: it would load the "
                          "second stage of boot_b only to run the executor") != NULL);
    /* misc 不到 64 KiB、读不了：拒绝，misc=small / read */
    fake_misc(misc, 0, 0, 0);
    CHECK(run_s1_check(&m, mb, 32u << 10, base, bytes, &c, err, sizeof err) == -1 && !strcmp(c.misc_why, "small"));
    CHECK(!strcmp(err, "ERR code=boot-no-gk3boot boot_a=ok boot_b=ok misc=small touched=no"));
    CHECK(run_s1_check(&m, (2u << 20) - 4096, 64u << 10, base, bytes, &c, err, sizeof err) == -1 && !strcmp(c.misc_why, "read"));
    /* 两槽都没有：ERR boot-no-gk3boot boot_a=<原因> boot_b=<原因>，不带 sel= */
    memset(disk + base[0], 0, lb + 8192);
    memcpy(disk + base[0], img[0], la);
    memset(disk + base[1], 0, lb + 8192);
    memcpy(disk + base[1], img[0], la);
    CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1);
    CHECK(!strcmp(err, "ERR code=boot-no-gk3boot boot_a=empty boot_b=empty touched=no"));
    CHECK(c.s1.slot == -1 && strstr(g_s1log, "first stage: neither boot_a nor boot_b has a second stage that it accepts") != NULL);

    /* 第二级要更新的第一级（s1abi=3）：拒绝的原因是这一版安装器太旧时报 bootimg-newer-gk3boot */
    {
        static uint8_t newer[64u << 10], npe[4096];
        static const char nmark[] = "xx gk3boot-second s1abi=3 0.6.0\0yy";
        size_t nn = fake_pe(npe, nmark, sizeof nmark), ln;
        memset(newer, 0, sizeof newer);
        ln = fake_bootimg(newer, 4096, npe, nn);
        /* boot_a 较新、boot_b 没有，刚装好的 misc（_a 可启动）：只差 boot_a 能用 */
        memset(disk + base[0], 0, 64u << 10);
        memcpy(disk + base[0], newer, ln);
        fake_misc(misc, 0, 0, 0);
        CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1);
        CHECK(!strcmp(c.why[0], "newer-abi") && c.abi[0] == 3 && !c.abi[1] && c.s1.slot == -1);
        CHECK(!strcmp(err, "ERR code=bootimg-newer-gk3boot why=newer-abi abi=3 boot_a=newer-abi boot_b=empty touched=no"));
        CHECK(strstr(g_s1log, "boot_a: gk3boot second stage for a newer first stage (first-stage ABI 3, this installer's is 2)\n") &&
              strstr(g_s1log, "first stage of a newer installer (first-stage ABI 3): would boot Android from boot_a\n"));
        /* boot_a 较新、boot_b 带着这一版的第二级、BCAB 里 _b 不可启动：第一级标掉 _a 之后 noslot；更新的第一级能启动 _a */
        memset(disk + base[1], 0, lb + 8192);
        memcpy(disk + base[1], img[1], lb);
        CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1 && c.s1.kind == GK3_SEL_NOSLOT);
        CHECK(!strcmp(err, "ERR code=bootimg-newer-gk3boot why=newer-abi abi=3 boot_a=newer-abi boot_b=ok touched=no"));
        /* 同上、_b 可启动：这一版的第一级会标掉 _a、退回 _b，更新的第一级启动 _a：拒绝（不能把较新的槽回退掉） */
        bcab_slot(misc, 1, 14, 1, 1);
        CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1 && c.s1.kind == GK3_SEL_BOOT && c.s1.slot == 1);
        CHECK(!strcmp(err, "ERR code=bootimg-newer-gk3boot why=newer-abi abi=3 boot_a=newer-abi boot_b=ok touched=no"));
        CHECK(strstr(g_s1log, "first stage of a newer installer (first-stage ABI 3): would boot Android from boot_a; this installer's "
                              "would mark boot_a unbootable and boot the older boot_b instead\n") != NULL);
        /* 第一级 ABI 升级的 OTA 刚完成：_a（新 ROM，ABI 3）已标成功，_b（上一版 ROM，ABI 2）仍可启动：同样拒绝 */
        bcab_slot(misc, 0, 15, 1, 1);
        bcab_slot(misc, 1, 14, 6, 0);
        CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1);
        CHECK(!strcmp(err, "ERR code=bootimg-newer-gk3boot why=newer-abi abi=3 boot_a=newer-abi boot_b=ok touched=no"));
        /* OTA 下载中断：较新的 _a 在 BCAB 里不可启动，_b（ABI 2）已标成功：两种第一级都启动 _b，照常修复 */
        bcab_slot(misc, 0, 15, 0, 0);
        bcab_slot(misc, 1, 14, 1, 1);
        CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == 0 && !err[0] && c.s1.slot == 1 && !c.s1.marked);
        /* _b 是 active、较新的 _a 不可启动：两种第一级都启动 _b，照常修复 */
        bcab_slot(misc, 0, 14, 0, 0);
        bcab_slot(misc, 1, 15, 6, 0);
        CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == 0 && !err[0] && c.s1.slot == 1);
        /* 较新的那一槽在 BCAB 里不可启动、另一槽没有第二级：更新的第一级同样起不来，照旧报 boot-no-gk3boot */
        memset(disk + base[1], 0, lb + 8192);
        memcpy(disk + base[1], img[0], la);
        fake_misc(misc, 1, 0, 0);
        CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1);
        CHECK(!strcmp(err, "ERR code=boot-no-gk3boot boot_a=newer-abi boot_b=empty touched=no"));
        /* 两槽都较新（ABI 3 与 4）：abi= 取大的 */
        {
            static uint8_t n4[64u << 10], p4[4096];
            static const char m4[] = "gk3boot-second s1abi=4 0.7.0";
            size_t l4 = fake_bootimg(n4, 4096, p4, fake_pe(p4, m4, sizeof m4));
            memset(disk + base[1], 0, lb + 8192);
            memcpy(disk + base[1], n4, l4);
            fake_misc(misc, 0, 0, 0);
            CHECK(run_s1_check(&m, mb, 64u << 10, base, bytes, &c, err, sizeof err) == -1);
            CHECK(!strcmp(err, "ERR code=bootimg-newer-gk3boot why=newer-abi abi=4 boot_a=newer-abi boot_b=newer-abi touched=no"));
        }
        /* misc 读不了：与较新的第二级无关，照旧报 boot-no-gk3boot（两槽都没有这一版认得的第二级） */
        CHECK(run_s1_check(&m, mb, 32u << 10, base, bytes, &c, err, sizeof err) == -1 && !strncmp(err, "ERR code=boot-no-gk3boot ", 25));
    }
}

static void test_manifest(void)
{
    static const char m[] =
        "1111111111111111111111111111111111111111111111111111111111111111  crDroid-12.6-gaokun3.zip\n"
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA  boot.img\r\n"
        "2222222222222222222222222222222222222222222222222222222222222222 *super.img.zst\n"
        "3333333333333333333333333333333333333333333333333333333333333333  super.img.zst.part\n";
    char out[65];
    CHECK(gk3w_manifest_hash((const uint8_t *)m, sizeof m - 1, "boot.img", out) == 0 && out[0] == 'a' && out[63] == 'a');
    CHECK(gk3w_manifest_hash((const uint8_t *)m, sizeof m - 1, "super.img.zst", out) == 0 && out[0] == '2');
    CHECK(gk3w_manifest_hash((const uint8_t *)m, sizeof m - 1, "super.img", out) == -1);
    CHECK(gk3w_manifest_hash((const uint8_t *)m, sizeof m - 1, "recovery.img", out) == -1);
}

int main(void)
{
    test_s2_check();
    test_s1_eval();
    test_s1_check_disk();
    test_s2_fail();
    test_manifest();
    test_gptw();
    test_bl_state();
    test_mft_free_runs();
    test_mft_split();
    test_mft_plan();
    test_mft_summary();
    test_blkey();
    test_entry_names();
    test_entry_cleanup();
    test_esp_texts();
    test_content_kind();
    test_windows_boot_manager();
    test_fallback_decide();
    test_enc();
    test_line();
    test_free_factory();
    test_free_middle();
    test_free_edges();
    printf("%d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
