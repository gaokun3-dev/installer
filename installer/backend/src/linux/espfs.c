/* gk3l：gk3w_efs 的 POSIX 实现（说明见 espfs.h）。 */
#define _GNU_SOURCE
#include "espfs.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "files.h"
#include "lx.h"

static void path_of(const gk3l_efs *x, const char *rel, char *out, size_t cap)
{
    if (rel && *rel)
        snprintf(out, cap, "%s/%s", x->root, rel);
    else
        snprintf(out, cap, "%s", x->root);
}

/* 上级目录建好（rel 里最后一个 / 之前的部分） */
static int mkparent(gk3l_efs *x, const char *path)
{
    char d[4400], *slash;
    snprintf(d, sizeof d, "%s", path);
    slash = strrchr(d, '/');
    if (!slash || slash == d)
        return 0;
    *slash = 0;
    return gk3l_mkdirs(d);
}

static int fs_read(void *ctx, const char *rel, uint8_t **data, size_t *len, size_t max)
{
    gk3l_efs *x = ctx;
    char p[4400];
    int err;
    path_of(x, rel, p, sizeof p);
    x->err = 0;
    err = gk3l_read_file(p, data, len, max);
    if (!err)
        return 0;
    if (err == ENOENT || err == ENOTDIR)
        return 1;
    x->err = err;
    return -1;
}

static int fs_kind(void *ctx, const char *rel)
{
    gk3l_efs *x = ctx;
    char p[4400];
    struct stat st;
    path_of(x, rel, p, sizeof p);
    x->err = 0;
    if (stat(p, &st)) {
        if (errno == ENOENT || errno == ENOTDIR)
            return 0;
        x->err = errno;
        return -1;
    }
    return S_ISDIR(st.st_mode) ? 2 : 1;
}

static int64_t fs_size(void *ctx, const char *rel)
{
    gk3l_efs *x = ctx;
    char p[4400];
    path_of(x, rel, p, sizeof p);
    return gk3l_file_size(p);
}

static int fs_list(void *ctx, const char *rel, int (*cb)(void *arg, const char *name, int is_dir), void *arg)
{
    gk3l_efs *x = ctx;
    char p[4400], q[4700];
    DIR *d;
    struct dirent *de;
    int r = 0;
    path_of(x, rel, p, sizeof p);
    x->err = 0;
    if (!(d = opendir(p))) {
        if (errno == ENOENT || errno == ENOTDIR)
            return 0;
        x->err = errno;
        return -1;
    }
    errno = 0;
    while (!r && (de = readdir(d))) {
        int dir;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (de->d_type == DT_DIR || de->d_type == DT_REG) {
            dir = de->d_type == DT_DIR;
        } else {
            snprintf(q, sizeof q, "%s/%s", p, de->d_name);
            dir = gk3l_is_dir(q);
        }
        r = cb(arg, de->d_name, dir);
        errno = 0;
    }
    if (!r && errno) {
        x->err = errno;
        r = -1;
    }
    closedir(d);
    return r;
}

static int fs_write(void *ctx, const char *rel, const uint8_t *data, size_t len)
{
    gk3l_efs *x = ctx;
    char p[4400];
    path_of(x, rel, p, sizeof p);
    x->err = mkparent(x, p);
    if (!x->err)
        x->err = gk3l_write_file(p, data, len);
    return x->err ? -1 : 0;
}

static int fs_replace(void *ctx, const char *rel, const uint8_t *data, size_t len)
{
    gk3l_efs *x = ctx;
    char p[4400];
    path_of(x, rel, p, sizeof p);
    x->err = mkparent(x, p);
    if (!x->err)
        x->err = gk3l_replace_file(p, data, len);
    return x->err ? -1 : 0;
}

static int fs_rename(void *ctx, const char *from, const char *to)
{
    gk3l_efs *x = ctx;
    char a[4400], b[4400];
    path_of(x, from, a, sizeof a);
    path_of(x, to, b, sizeof b);
    x->err = rename(a, b) ? errno : 0;
    return x->err ? -1 : 0;
}

static int fs_remove(void *ctx, const char *rel)
{
    gk3l_efs *x = ctx;
    char p[4400];
    path_of(x, rel, p, sizeof p);
    x->err = unlink(p) && errno != ENOENT ? errno : 0;
    return x->err ? -1 : 0;
}

static int fs_rmtree(void *ctx, const char *rel)
{
    gk3l_efs *x = ctx;
    char p[4400];
    path_of(x, rel, p, sizeof p);
    x->err = gk3l_exists(p) ? gk3l_rm_rf(p) : 0;
    return x->err ? -1 : 0;
}

static int64_t fs_free_kib(void *ctx)
{
    gk3l_efs *x = ctx;
    struct statvfs sv;
    if (statvfs(x->root, &sv)) {
        x->err = errno;
        return -1;
    }
    return (int64_t)((uint64_t)sv.f_bavail * sv.f_frsize / 1024);
}

static int fs_fail(void *ctx, gk3w_touched t, const char *code, const char *rel, const char *human)
{
    gk3l_efs *x = ctx;
    if (x->dev[0]) {
        gk3l_err_kv2(t, code, "esp", x->dev, rel && *rel ? "file" : NULL, rel, human, x->err);
    } else {
        char p[4400];
        path_of(x, rel, p, sizeof p);
        gk3l_err_kv(t, code, "file", p, human, x->err);
    }
    return -1;
}

void gk3l_efs_init(gk3l_efs *x, const char *root, const char *dev)
{
    memset(x, 0, sizeof *x);
    snprintf(x->root, sizeof x->root, "%s", root);
    snprintf(x->dev, sizeof x->dev, "%s", dev ? dev : "");
    x->fs.ctx = x;
    x->fs.read = fs_read;
    x->fs.kind = fs_kind;
    x->fs.size = fs_size;
    x->fs.list = fs_list;
    x->fs.write = fs_write;
    x->fs.replace = fs_replace;
    x->fs.rename = fs_rename;
    x->fs.remove = fs_remove;
    x->fs.rmtree = fs_rmtree;
    x->fs.free_kib = fs_free_kib;
    x->fs.fail = fs_fail;
    x->fs.log = gk3l_log;
}

int gk3l_esp_android(const char *root)
{
    static gk3l_efs x;
    gk3l_efs_init(&x, root, "esp");
    return gk3w_esp_android(&x.fs);
}
