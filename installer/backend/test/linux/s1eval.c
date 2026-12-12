/* 容器测试用（test-live.sh）：按第一级的规则（gk3boot 规格 5.3、5.4），在主机上求这块 ESP 加上 misc 里的 GK3 记录会
 * 加载哪个第二级。决定用 libgk3core 的 gk3_s1_decide 与 gk3_s1_scan_skip，与第一级同一份代码；"版本目录能用"
 * 只看 EFI/gk3boot/<版本>/gk3boot.efi 存在且非空（第一级的 dir_ok 也只做到这一步）。
 *
 *   s1eval --esp <挂载点> [--misc <misc 分区或文件>]
 *   → 一行 "S1 ver=<版本> via=trial|cur|pointer|scan"，找不到时 "S1 none"（退出码 1）；没有第一级时 "S1 no-stage1"（2）
 *
 * 编法（容器里）：gcc -std=gnu11 -I<gk3boot>/core/include s1eval.c <gk3boot>/core/src/(*).c -o s1eval */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "gk3core.h"

static const char *g_esp;

static int file_size(const char *rel)
{
    char p[4096];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", g_esp, rel);
    return stat(p, &st) || !S_ISREG(st.st_mode) ? -1 : (int)st.st_size;
}

static bool dir_ok(void *ctx, const char *ver)
{
    char rel[256];
    (void)ctx;
    snprintf(rel, sizeof rel, "EFI/gk3boot/%s/gk3boot.efi", ver);
    return file_size(rel) > 0;
}

static size_t read_rel(const char *rel, uint8_t *buf, size_t cap)
{
    char p[4096];
    FILE *f;
    size_t n;
    snprintf(p, sizeof p, "%s/%s", g_esp, rel);
    if (!(f = fopen(p, "rb")))
        return 0;
    n = fread(buf, 1, cap, f);
    fclose(f);
    return n;
}

int main(int argc, char **argv)
{
    const char *misc = NULL;
    uint8_t rec[GK3_REC_SIZE], buf[512];
    bool rec_ok = false, rec_wr = false, have_req = false;
    gk3_s2req req;
    gk3_s1plan plan;
    size_t n;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--esp"))
            g_esp = argv[i + 1];
        else if (!strcmp(argv[i], "--misc"))
            misc = argv[i + 1];
    }
    if (!g_esp) {
        fprintf(stderr, "usage: s1eval --esp DIR [--misc DEV]\n");
        return 3;
    }
    if (file_size("EFI/gk3boot/gk3boot.efi") <= 0) {
        printf("S1 no-stage1\n");
        return 2;
    }
    memset(rec, 0, sizeof rec);
    if (misc) {
        FILE *f = fopen(misc, "rb");
        if (f && !fseek(f, GK3_MISC_GK3_OFF, SEEK_SET) && fread(rec, 1, sizeof rec, f) == sizeof rec) {
            gk3_err v = gk3_rec_validate(rec);
            rec_ok = v == GK3_OK;
            rec_wr = v != GK3_EVERSION;
        }
        if (f)
            fclose(f);
    }
    if ((n = read_rel("EFI/gk3boot/trial", buf, GK3_S2REQ_MAX + 1)) && n <= GK3_S2REQ_MAX)
        have_req = gk3_s2req_parse(buf, n, &req) == GK3_OK;
    gk3_s1_decide(rec, rec_ok, rec_wr, have_req ? &req : NULL, dir_ok, NULL, &plan);
    if (plan.rec_write && have_req && rec_wr)
        rec_ok = true;   /* 采纳登记（必要时重建了记录） */
    for (unsigned i = 0; i < plan.n; i++)
        if (dir_ok(NULL, plan.c[i].ver)) {
            printf("S1 ver=%s via=%s\n", plan.c[i].ver, plan.c[i].kind == GK3_S1C_TRIAL ? "trial" : "cur");
            return 0;
        }
    if ((n = read_rel("EFI/gk3boot/current", buf, 64))) {
        char v[64];
        size_t k = 0;
        while (k < n && k < 63 && buf[k] != '\n' && buf[k] != '\r')
            k++;
        memcpy(v, buf, k);
        v[k] = 0;
        if (gk3_s2_ver_ok(v) && dir_ok(NULL, v)) {
            printf("S1 ver=%s via=pointer\n", v);
            return 0;
        }
    }
    {
        char p[4096], best[64] = "";
        DIR *d;
        struct dirent *de;
        snprintf(p, sizeof p, "%s/EFI/gk3boot", g_esp);
        if ((d = opendir(p))) {
            while ((de = readdir(d)))
                if (gk3_s2_ver_ok(de->d_name) && dir_ok(NULL, de->d_name) &&
                    !gk3_s1_scan_skip(rec, rec_ok, have_req ? &req : NULL, de->d_name) &&
                    (!best[0] || gk3_s2_ver_cmp(de->d_name, best) > 0))
                    snprintf(best, sizeof best, "%s", de->d_name);
            closedir(d);
        }
        if (best[0]) {
            printf("S1 ver=%s via=scan\n", best);
            return 0;
        }
    }
    printf("S1 none\n");
    return 1;
}
