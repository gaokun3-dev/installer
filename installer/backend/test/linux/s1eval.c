/* 容器测试用（test-live.sh）：按 gk3boot 第一级的规则，在主机上求这块盘开机时第一级会从哪一槽加载第二级。
 * 求值用安装器的 src/s1sel.c（gk3w_s1_eval，修复引导换上第一级之前也用它；选槽是 libgk3core 的 gk3_s1_select，与第一级
 * 同一个函数，不扣 tries）。second 段按第一级的 load_s2 的判据看（头按分区大小解析、second 段不空且不超过
 * GK3_S2IMG_MAX、gk3_s2img_check）。ESP 上的第一级要带第一级 ABI 2 的标记 "gk3boot-stage1 <版本> s1abi=2"。
 *
 *   s1eval --esp <挂载点> --misc <misc 分区> --boot-a <boot_a 分区> --boot-b <boot_b 分区>
 *   → 一行 "S1 slot=<a|b> ver=<第二级的版本串> sel=<boot|bcab_invalid|noslot|merging>"（slot 是加载第二级的那一槽，
 *     sel 是最后一轮的选槽种类：noslot、merging 时第一级只为执行端加载第二级）；两槽都没有可用的第二级时
 *     "S1 none"（退出码 1）；ESP 上没有第一级、或不是第一级 ABI 2 的时 "S1 no-stage1"（2）
 *
 * 编法（容器里）：gcc -std=gnu11 -I<gk3boot>/core/include s1eval.c ../../src/s1sel.c <gk3boot>/core/src/(*).c -o s1eval */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "gk3core.h"

#include "../../src/s1sel.h"

#define HDR_LEN 4096u

static const char *g_boot[2];

/* 整个读进内存（malloc），最多 max 字节；读不了返回 NULL */
static uint8_t *slurp(const char *path, size_t max, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b = malloc(max);
    *len = f && b ? fread(b, 1, max, f) : 0;
    if (f)
        fclose(f);
    if (!*len) {
        free(b);
        return NULL;
    }
    return b;
}

/* ESP 上的第一级带 "gk3boot-stage1 <版本> s1abi=2"（后接 NUL） */
static int stage1_ok(const char *esp)
{
    static const char tag[] = "gk3boot-stage1 ", abi[] = " s1abi=2";
    char p[4096];
    size_t n, tl = sizeof tag - 1, al = sizeof abi - 1;
    uint8_t *b;
    int ok = 0;
    snprintf(p, sizeof p, "%s/EFI/gk3boot/gk3boot.efi", esp);
    if (!(b = slurp(p, 1u << 20, &n)) || n < 2 || memcmp(b, "MZ", 2)) {
        free(b);
        return 0;
    }
    for (size_t i = 0; !ok && i + tl < n; i++) {
        size_t k = i + tl;
        if (memcmp(b + i, tag, tl))
            continue;
        while (k < n && b[k] && b[k] != ' ')
            k++;
        ok = k > i + tl && k + al < n && !memcmp(b + k, abi, al) && !b[k + al];
    }
    free(b);
    return ok;
}

/* 这一槽的 second 段里是第二级：版本串写进 ver */
static int s2_ok(unsigned slot, char ver[GK3_S2_VER_MAX + 1])
{
    struct stat st;
    FILE *f = fopen(g_boot[slot], "rb");
    uint8_t h[HDR_LEN], *s = NULL;
    gk3_bootimg b;
    uint64_t size = 0;
    int ok = 0;
    if (!f)
        return 0;
    /* 分区（块设备）的大小：读到尾的偏移；普通文件用 st_size */
    if (!fstat(fileno(f), &st) && S_ISREG(st.st_mode))
        size = (uint64_t)st.st_size;
    else if (!fseek(f, 0, SEEK_END))
        size = (uint64_t)ftell(f);
    if (fseek(f, 0, SEEK_SET) || fread(h, 1, sizeof h, f) != sizeof h || gk3_bootimg_parse(h, sizeof h, size, &b) ||
        !b.second_size || b.second_size > GK3_S2IMG_MAX || !(s = malloc(b.second_size)) ||
        fseek(f, (long)b.second_off, SEEK_SET) || fread(s, 1, b.second_size, f) != b.second_size)
        goto out;
    ok = gk3_s2img_check(s, b.second_size, ver) == GK3_OK;
out:
    free(s);
    fclose(f);
    return ok;
}

int main(int argc, char **argv)
{
    const char *esp = NULL, *misc = NULL;
    uint8_t *m;
    char ver[2][GK3_S2_VER_MAX + 1];
    int ok[2];
    size_t n;
    gk3w_s1_result r;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--esp"))
            esp = argv[i + 1];
        else if (!strcmp(argv[i], "--misc"))
            misc = argv[i + 1];
        else if (!strcmp(argv[i], "--boot-a"))
            g_boot[0] = argv[i + 1];
        else if (!strcmp(argv[i], "--boot-b"))
            g_boot[1] = argv[i + 1];
    }
    if (!esp || !misc || !g_boot[0] || !g_boot[1]) {
        fprintf(stderr, "usage: s1eval --esp DIR --misc DEV --boot-a DEV --boot-b DEV\n");
        return 3;
    }
    if (!stage1_ok(esp)) {
        printf("S1 no-stage1\n");
        return 2;
    }
    if (!(m = slurp(misc, GK3_MISC_READ_SIZE, &n)) || n != GK3_MISC_READ_SIZE) {
        fprintf(stderr, "s1eval: cannot read 64 KiB of %s\n", misc);
        return 3;
    }
    for (unsigned k = 0; k < 2; k++)
        ok[k] = s2_ok(k, ver[k]);
    gk3w_s1_eval(m, ok, &r);
    free(m);
    if (r.slot < 0) {
        printf("S1 none\n");
        return 1;
    }
    printf("S1 slot=%c ver=%s sel=%s\n", 'a' + r.slot, ver[r.slot], gk3w_s1_kind_name(r.kind));
    return 0;
}
