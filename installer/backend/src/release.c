/* 安装文件的体检与展开（说明见 release.h）。 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200112L   /* posix_memalign */
#endif
#include "release.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zstd.h"

void *gk3w_aligned_alloc(size_t n)
{
#ifdef _WIN32
    return _aligned_malloc(n, 4096);
#else
    void *p = NULL;
    return posix_memalign(&p, 4096, n) ? NULL : p;
#endif
}

void gk3w_aligned_free(void *p)
{
#ifdef _WIN32
    _aligned_free(p);
#else
    free(p);
#endif
}

gk3w_boot_err gk3w_boot_check(gk3w_boot *bi)
{
    long n;
    if (gk3_bootimg_parse(bi->img, bi->len, GK3W_BOOT_MAX, &bi->b) || bi->b.total_size > bi->len)
        return GK3W_BOOT_UNPACK;
    /* 与 gk3-bootimg.py 相同的体检：只认 v2，三段都不空，内核是 PE，dtb 是 FDT */
    if (bi->b.version != 2 || !bi->b.kernel_size || !bi->b.ramdisk_size || !bi->b.dtb_size ||
        memcmp(bi->img + bi->b.kernel_off, "MZ", 2) || memcmp(bi->img + bi->b.dtb_off, "\xd0\x0d\xfe\xed", 4))
        return GK3W_BOOT_NOT_V2;
    n = gk3_bootimg_cmdline(&bi->b, bi->cmdline, sizeof bi->cmdline);
    if (n <= 0)
        return GK3W_BOOT_NO_CMDLINE;
    for (long i = 0; i < n; i++)
        if ((unsigned char)bi->cmdline[i] < 0x20 || (unsigned char)bi->cmdline[i] > 0x7e)
            return GK3W_BOOT_BAD_CMDLINE;
    /* 与gk3boot.efi同一判据（gk3_ramdisk_scan）：解不开时按没有处理，gk3boot也是这样 */
    {
        static unsigned char work[GK3_RD_WORK_SIZE];
        unsigned found = 0;
        (void)gk3_ramdisk_scan(bi->img + bi->b.ramdisk_off, bi->b.ramdisk_size, work, GK3_RD_FIRST_STAGE, &found, NULL);
        bi->first_stage = !!(found & GK3_RD_FIRST_STAGE);
    }
    return GK3W_BOOT_OK;
}

const char *gk3w_boot_strerror(gk3w_boot_err e)
{
    switch (e) {
    case GK3W_BOOT_OK: return "ok";
    case GK3W_BOOT_UNPACK: return "boot.img cannot be unpacked (disk not touched)";
    case GK3W_BOOT_NOT_V2: return "boot.img is not a v2 image with a dtb, or its kernel / dtb is malformed (disk not touched)";
    case GK3W_BOOT_NO_CMDLINE: return "boot.img has no kernel command line (disk not touched)";
    case GK3W_BOOT_BAD_CMDLINE: return "the boot.img command line has non-ASCII or control characters (disk not touched)";
    }
    return "?";
}

/* 第二级的标记 "gk3boot-second s1abi=<N> " 里比这一版第一级的 ABI 大的 N（十进制，最多 9 位，后接空格）：取最大的，
 * 没有返回 0。只在 PE 检查已通过、却没有这一版认得的标记时看 */
static unsigned newer_abi(const uint8_t *s, size_t n)
{
    static const char tag[] = "gk3boot-second s1abi=";
    const size_t tl = sizeof tag - 1;
    unsigned best = 0;
    for (size_t i = 0; i + tl < n; i++) {
        size_t k = i + tl;
        unsigned v = 0, digits = 0;
        if (s[i] != (uint8_t)tag[0] || memcmp(s + i, tag, tl))
            continue;
        for (; k < n && s[k] >= '0' && s[k] <= '9' && digits < 9; k++, digits++)
            v = v * 10 + (unsigned)(s[k] - '0');
        if (digits && k < n && s[k] == ' ' && v > GK3_S1_ABI && v > best)
            best = v;
    }
    return best;
}

const char *gk3w_s2_check(const gk3_bootimg *b, const uint8_t *s, char *ver, unsigned *abi)
{
    unsigned n;
    ver[0] = 0;
    if (abi)
        *abi = 0;
    if (!b->second_size)
        return "empty";
    if (b->second_size > GK3_S2IMG_MAX)
        return "too-large";
    switch (gk3_s2img_check(s, b->second_size, ver)) {
    case GK3_OK: return NULL;
    case GK3_EMAGIC: return "not-pe";
    case GK3_EINVAL: return "bad-pe";
    default: break;
    }
    /* PE 对、没有这一版第一级认得的标记：标记里的第一级 ABI 更大时，是给更新的安装器的 ROM */
    if (!(n = newer_abi(s, b->second_size)))
        return "no-marker";
    if (abi)
        *abi = n;
    return "newer-abi";
}

int gk3w_s2_fail(const char *why, unsigned abi, gk3w_touched t)
{
    gk3w_line l = {0};
    gk3w_line_begin(&l, "ERR");
    if (abi) {
        gk3w_line_kv(&l, "code", "bootimg-newer-gk3boot");
        gk3w_line_kv(&l, "why", why);
        gk3w_line_u64(&l, "abi", abi);
        gk3w_fail(&l, t,
                  "boot.img has a gk3boot second stage for a newer first stage (first-stage ABI in abi=) than this installer's: "
                  "use a newer version of the installer (disk not touched)");
    } else {
        gk3w_line_kv(&l, "code", "bootimg-no-gk3boot");
        gk3w_line_kv(&l, "why", why);
        gk3w_fail(&l, t,
                  "boot.img has no gk3boot second stage that this installer's first stage accepts (in its second section); the "
                  "first stage would refuse to boot Android from it (disk not touched)");
    }
    gk3w_line_free(&l);
    return -1;
}

const char *gk3w_s2_check_part(gk3w_disk_read_fn rd, void *ctx, uint64_t base, uint64_t bytes, char *ver, unsigned *abi)
{
    gk3_bootimg b;
    uint8_t *h, *s;
    uint64_t start, end;
    const char *why;
    ver[0] = 0;
    if (abi)
        *abi = 0;
    if (bytes < 4096 || !(h = gk3w_aligned_alloc(4096)))
        return bytes < 4096 ? "header" : "nomem";
    if (rd(ctx, base, h, 4096)) {
        gk3w_aligned_free(h);
        return "read";
    }
    why = gk3_bootimg_parse(h, 4096, bytes, &b) ? "header" : NULL;
    gk3w_aligned_free(h);
    if (why)
        return why;
    /* 大小不合格的不读（gk3w_s2_check 先查大小） */
    if (!b.second_size || b.second_size > GK3_S2IMG_MAX)
        return gk3w_s2_check(&b, NULL, ver, abi);
    /* 按 4096 对齐读：second 段的起点按页对齐，页可以是 2 KiB。gk3_bootimg_parse 已查过它在分区之内 */
    start = b.second_off / 4096 * 4096;
    end = (b.second_off + b.second_size + 4095) / 4096 * 4096;
    if (end > bytes)
        end = bytes;
    if (!(s = gk3w_aligned_alloc((size_t)(end - start))))
        return "nomem";
    why = rd(ctx, base + start, s, (size_t)(end - start)) ? "read" : gk3w_s2_check(&b, s + (b.second_off - start), ver, abi);
    gk3w_aligned_free(s);
    return why;
}

static const char *merge_name(uint8_t m)
{
    static const char *const n[] = {"none", "unknown", "snapshotted", "merging", "cancelled"};
    return m < sizeof n / sizeof n[0] ? n[m] : "?";
}

/* "boot_a"、"boot_b"、"boot_a and boot_b"（marked 的 bit 0、bit 1） */
static const char *slots_name(unsigned marked)
{
    return marked == 3 ? "boot_a and boot_b" : marked == 2 ? "boot_b" : "boot_a";
}

/* BCAB 与第一级会怎么做，记进日志 */
static void log_s1(void (*log)(const char *fmt, ...), const uint8_t *misc, const gk3w_s1_result *r)
{
    const uint8_t *bc = misc + GK3_MISC_BCAB_OFF;
    char marks[96] = "";
    int s = r->slot;
    if (r->kind == GK3_SEL_BCAB_INVALID) {
        log("misc: the boot control block (BCAB) is not valid (%s); hint slot _%c", gk3_strerror(r->bcab_err), 'a' + r->hint);
    } else {
        gk3_slot_info si[2];
        gk3_bcab_get_slot(bc, 0, &si[0]);
        gk3_bcab_get_slot(bc, 1, &si[1]);
        log("misc: BCAB _a priority %u tries %u successful %s, _b priority %u tries %u successful %s; hint slot _%c; virtual A/B "
            "merge status %s",
            (unsigned)si[0].priority, (unsigned)si[0].tries, si[0].successful ? "yes" : "no", (unsigned)si[1].priority,
            (unsigned)si[1].tries, si[1].successful ? "yes" : "no", 'a' + r->hint, merge_name(r->merge));
    }
    if (r->marked)
        snprintf(marks, sizeof marks, " after marking %s unbootable (no second stage)", slots_name(r->marked));
    if (s < 0)
        log("first stage: neither boot_a nor boot_b has a second stage that it accepts: it would stop at its error screen, and "
            "Android would not start");
    else if (r->kind == GK3_SEL_BOOT)
        log("first stage: boots Android from boot_%c%s", 'a' + s, marks);
    else if (r->kind == GK3_SEL_BCAB_INVALID)
        log("first stage: leaves the BCAB as it is and boots Android from boot_%c%s", 'a' + s,
            (unsigned)s == r->hint ? " (the hint slot)" : " (the hint slot has no second stage)");
    else
        log("first stage: %s%s: it would load the second stage of boot_%c only to run the executor (fastboot), and Android "
            "would not start",
            r->kind == GK3_SEL_MERGING ? "a virtual A/B merge is in progress and the active slot is not bootable"
                                       : "no slot is bootable in the BCAB",
            marks, 'a' + s);
}

int gk3w_s1_check_disk(gk3w_disk_read_fn rd, void *ctx, uint64_t misc_base, uint64_t misc_bytes, const uint64_t base[2],
                       const uint64_t bytes[2], void (*log)(const char *fmt, ...), gk3w_touched t, gk3w_s1_check *out)
{
    gk3w_line l = {0};
    uint8_t *m = NULL;
    int s2ok[2];
    unsigned newer = 0;
    memset(out, 0, sizeof *out);
    for (int k = 0; k < 2; k++) {
        out->why[k] = gk3w_s2_check_part(rd, ctx, base[k], bytes[k], out->ver[k], &out->abi[k]);
        s2ok[k] = !out->why[k];
        if (out->abi[k])
            log("boot_%c: gk3boot second stage for a newer first stage (first-stage ABI %u, this installer's is %u)", 'a' + k,
                out->abi[k], (unsigned)GK3_S1_ABI);
        else if (out->why[k])
            log("boot_%c: no gk3boot second stage for this first stage (%s)", 'a' + k, out->why[k]);
        else
            log("boot_%c: gk3boot %s second stage", 'a' + k, out->ver[k]);
    }
    /* 第一级读 misc 的前 64 KiB，读不了、不到 64 KiB 时走终止路径 */
    if (misc_bytes < GK3_MISC_READ_SIZE)
        out->misc_why = "small";
    else if (!(m = gk3w_aligned_alloc(GK3_MISC_READ_SIZE)))
        out->misc_why = "nomem";
    else if (rd(ctx, misc_base, m, GK3_MISC_READ_SIZE))
        out->misc_why = "read";
    if (out->misc_why) {
        log("misc: cannot read its first 64 KiB (%s); the first stage could not start Android either", out->misc_why);
    } else {
        gk3w_s1_eval(m, s2ok, &out->s1);
        log_s1(log, m, &out->s1);
        /* 有一槽的第二级要更新的第一级：把它当作可用再求一次（更新的安装器的第一级会怎么做）。
         *   - 这一版的第一级不会启动 Android，那样就会：换成更新的安装器就能修复；
         *   - 那样启动的是较新的那一槽，这一版的第一级却启动另一槽：换上它就把较新的那一槽标为不可启动（写进 BCAB，
         *     一直留着）、退回旧槽，例如第一级 ABI 升级的 OTA 刚完成、新槽已标成功而旧槽仍可启动时。旧槽的 ROM 安全补丁
         *     级别更低，开机会卡在 keyblob 的补丁级别检查上。两种都拒绝。
         * 那样启动的也是同一槽时照常修复：例如 OTA 下载中断，较新的那一槽在 BCAB 里不可启动 */
        if (out->abi[0] || out->abi[1]) {
            const int alt[2] = {s2ok[0] || out->abi[0], s2ok[1] || out->abi[1]};
            const unsigned top = out->abi[0] > out->abi[1] ? out->abi[0] : out->abi[1];
            gk3w_s1_result r;
            gk3w_s1_eval(m, alt, &r);
            if (gk3w_s1_boots_android(&r) && !gk3w_s1_boots_android(&out->s1)) {
                newer = top;
                log("first stage of a newer installer (first-stage ABI %u): would boot Android from boot_%c", newer, 'a' + r.slot);
            } else if (gk3w_s1_boots_android(&r) && r.slot != out->s1.slot && out->abi[r.slot]) {
                newer = top;
                log("first stage of a newer installer (first-stage ABI %u): would boot Android from boot_%c; this installer's would "
                    "mark boot_%c unbootable and boot the older boot_%c instead",
                    newer, 'a' + r.slot, 'a' + r.slot, 'a' + out->s1.slot);
            }
        }
    }
    gk3w_aligned_free(m);
    if (!out->misc_why && gk3w_s1_boots_android(&out->s1) && !newer)
        return 0;
    gk3w_line_begin(&l, "ERR");
    if (newer) {
        gk3w_line_kv(&l, "code", "bootimg-newer-gk3boot");
        gk3w_line_kv(&l, "why", "newer-abi");
        gk3w_line_u64(&l, "abi", newer);
    } else {
        gk3w_line_kv(&l, "code", "boot-no-gk3boot");
    }
    gk3w_line_kv(&l, "boot_a", out->why[0] ? out->why[0] : "ok");
    gk3w_line_kv(&l, "boot_b", out->why[1] ? out->why[1] : "ok");
    if (newer) {
        gk3w_fail(&l, t,
                  "the gk3boot second stage on this disk is for a newer first stage (first-stage ABI in abi=) than this "
                  "installer's: use a newer version of the installer to repair the boot files (disk not touched)");
    } else if (out->why[0] && out->why[1]) {
        gk3w_fail(&l, t,
                  "neither boot_a nor boot_b has a gk3boot second stage that this installer's first stage accepts: with the new "
                  "boot manager, Android on this disk would not start. Install Android with apply instead (disk not touched)");
    } else if (out->misc_why) {
        gk3w_line_kv(&l, "misc", out->misc_why);
        gk3w_fail(&l, t,
                  "the first 64 KiB of misc cannot be read: the first stage of the new boot manager could not start Android on "
                  "this disk. Install Android with apply instead (disk not touched)");
    } else if (out->s1.kind == GK3_SEL_MERGING) {
        gk3w_line_kv(&l, "sel", gk3w_s1_kind_name(out->s1.kind));
        gk3w_fail(&l, t,
                  "a virtual A/B merge is in progress and the active slot is not bootable in the boot control block in misc: the "
                  "first stage of the new boot manager would run only the executor, and Android on this disk would not start. "
                  "Install Android with apply instead (disk not touched)");
    } else {
        gk3w_line_kv(&l, "sel", gk3w_s1_kind_name(out->s1.kind));
        gk3w_fail(&l, t,
                  "no slot with a gk3boot second stage is bootable in the boot control block in misc: the first stage of the new "
                  "boot manager would run only the executor, and Android on this disk would not start. Install Android with "
                  "apply instead (disk not touched)");
    }
    gk3w_line_free(&l);
    return -1;
}

int gk3w_manifest_hash(const uint8_t *m, size_t len, const char *name, char out[65])
{
    size_t i = 0, nl = strlen(name);
    while (i < len) {
        size_t e = i;
        while (e < len && m[e] != '\n')
            e++;
        /* "<64 hex>  <name>"，或 sha256sum 二进制模式的 "<64 hex> *<name>" */
        if (e - i >= 66 + nl && m[i + 64] == ' ' && (m[i + 65] == ' ' || m[i + 65] == '*') && !memcmp(m + i + 66, name, nl) &&
            (e - i == 66 + nl || (e - i == 67 + nl && m[e - 1] == '\r'))) {
            for (int k = 0; k < 64; k++)
                out[k] = (char)(m[i + k] >= 'A' && m[i + k] <= 'F' ? m[i + k] + 32 : m[i + k]);
            out[64] = 0;
            return 0;
        }
        i = e + 1;
    }
    return -1;
}

int gk3w_image_run(const gk3w_reader *rd, int zst, uint64_t limit, const gk3w_sparse_sink *sink, int prog, const char **why,
                   uint32_t *blk_sz)
{
    ZSTD_DCtx *dc = NULL;
    uint8_t *in = NULL, *out = NULL, *sbuf = NULL;
    gk3w_sparse s;
    uint64_t read_total = 0;
    size_t r = 1;
    unsigned last_pct = 0;
    int rc = -1;
    long got;

    *why = "open";
    if (!rd->size)
        goto out;
    *why = "nomem";
    in = malloc(GK3W_IO_CHUNK);
    out = malloc(GK3W_IO_CHUNK);
    sbuf = gk3w_aligned_alloc(GK3W_IO_CHUNK);
    dc = zst ? ZSTD_createDCtx() : NULL;
    if (!in || !out || !sbuf || (zst && !dc))
        goto out;
    /* release.sh 用 -19 --long 压：解码时放宽窗口上限（同 zstd -dc --long=31） */
    if (dc)
        ZSTD_DCtx_setParameter(dc, ZSTD_d_windowLogMax, 31);
    if (gk3w_sparse_init(&s, limit, sbuf, GK3W_IO_CHUNK))
        goto out;
    if (!zst)
        r = 0;
    while ((got = rd->read(rd->ctx, in, GK3W_IO_CHUNK)) > 0) {
        ZSTD_inBuffer ib = {in, (size_t)got, 0};
        read_total += (uint64_t)got;
        if (!zst && gk3w_sparse_feed(&s, in, (size_t)got, sink)) {
            *why = s.err;
            goto out;
        }
        while (zst && ib.pos < ib.size) {
            ZSTD_outBuffer ob = {out, GK3W_IO_CHUNK, 0};
            r = ZSTD_decompressStream(dc, &ob, &ib);
            if (ZSTD_isError(r)) {
                *why = "zstd-corrupt";
                goto out;
            }
            if (gk3w_sparse_feed(&s, out, ob.pos, sink)) {
                *why = s.err;
                goto out;
            }
        }
        if (prog) {
            unsigned pct = 30 + (unsigned)(read_total * 40 / rd->size);
            if (pct != last_pct) {
                fprintf(stderr, "PROGRESS %u write-super done_mib=%llu total_mib=%llu\n", pct,
                        (unsigned long long)(s.out_off >> 20), (unsigned long long)(gk3w_sparse_total(&s) >> 20));
                fflush(stderr);
                last_pct = pct;
            }
        }
    }
    if (got < 0) {
        *why = "read";
        goto out;
    }
    /* 读到文件尾时帧必须正好结束（r == 0）；否则把解码器里剩下的吐完，还不结束就是下载不完整 */
    while (r) {
        ZSTD_inBuffer ib = {in, 0, 0};
        ZSTD_outBuffer ob = {out, GK3W_IO_CHUNK, 0};
        r = ZSTD_decompressStream(dc, &ob, &ib);
        if (ZSTD_isError(r) || !ob.pos) {
            *why = "zst-truncated";
            goto out;
        }
        if (gk3w_sparse_feed(&s, out, ob.pos, sink)) {
            *why = s.err;
            goto out;
        }
    }
    if (gk3w_sparse_finish(&s, sink)) {
        *why = s.err;
        goto out;
    }
    if (blk_sz)
        *blk_sz = s.blk_sz;
    rc = 0;
out:
    if (dc)
        ZSTD_freeDCtx(dc);
    free(in);
    free(out);
    gk3w_aligned_free(sbuf);
    return rc;
}
