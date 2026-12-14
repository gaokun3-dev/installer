/* Windows：ESP 卷与本地目录上的文件操作、找 ESP（说明见 espw.h）。 */
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../esp.h"
#include "disk.h"
#include "espw.h"
#include "gk3core.h"
#include "win.h"

/* ── gk3w_efs ── */

static void wpath(const gk3w_wefs *x, const char *rel, wchar_t *out, size_t cap)
{
    wchar_t w[MAX_PATH];
    if (!rel || !*rel) {
        _snwprintf(out, cap, L"%ls", x->root);
    } else {
        gk3w_u2w(rel, w, MAX_PATH);
        for (wchar_t *p = w; *p; p++)
            if (*p == L'/')
                *p = L'\\';
        _snwprintf(out, cap, L"%ls%ls", x->root, w);
    }
    out[cap - 1] = 0;
}

static int not_found(DWORD e)
{
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
}

static int fs_kind(void *ctx, const char *rel)
{
    gk3w_wefs *x = ctx;
    wchar_t p[MAX_PATH * 2];
    DWORD a;
    wpath(x, rel, p, MAX_PATH * 2);
    x->err = 0;
    a = GetFileAttributesW(p);
    if (a == INVALID_FILE_ATTRIBUTES) {
        x->err = GetLastError();
        return not_found(x->err) ? (x->err = 0, 0) : -1;
    }
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? 2 : 1;
}

static int fs_read(void *ctx, const char *rel, uint8_t **data, size_t *len, size_t max)
{
    gk3w_wefs *x = ctx;
    wchar_t p[MAX_PATH * 2];
    int k = fs_kind(ctx, rel);
    *data = NULL;
    *len = 0;
    if (k <= 0)
        return k < 0 ? -1 : 1;
    if (k == 2) {
        x->err = ERROR_DIRECTORY;
        return -1;
    }
    wpath(x, rel, p, MAX_PATH * 2);
    if (gk3w_read_file(p, data, len, max)) {
        x->err = GetLastError();
        return -1;
    }
    return 0;
}

static int64_t fs_size(void *ctx, const char *rel)
{
    gk3w_wefs *x = ctx;
    wchar_t p[MAX_PATH * 2];
    WIN32_FILE_ATTRIBUTE_DATA a;
    wpath(x, rel, p, MAX_PATH * 2);
    if (!GetFileAttributesExW(p, GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return -1;
    return (int64_t)(((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow);
}

static int fs_list(void *ctx, const char *rel, int (*cb)(void *arg, const char *name, int is_dir), void *arg)
{
    gk3w_wefs *x = ctx;
    wchar_t p[MAX_PATH * 2], pat[MAX_PATH * 2 + 4];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int r = 0;
    wpath(x, rel, p, MAX_PATH * 2);
    _snwprintf(pat, MAX_PATH * 2 + 4, rel && *rel ? L"%ls\\*" : L"%ls*", p);
    pat[MAX_PATH * 2 + 3] = 0;
    x->err = 0;
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (not_found(e) || e == ERROR_NO_MORE_FILES || e == ERROR_DIRECTORY)
            return 0;
        x->err = e;
        return -1;
    }
    do {
        char n[MAX_PATH * 3];
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
            continue;
        gk3w_w2u(fd.cFileName, n, sizeof n);
        r = cb(arg, n, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    } while (!r && FindNextFileW(h, &fd));
    if (!r) {
        /* FindNextFileW 失败也可能是出错：只有 ERROR_NO_MORE_FILES 才是列完了。按列完处理的话，扫描会漏看条目或文件，
         * 据此做的删除判断就不可靠 */
        DWORD e = GetLastError();
        if (e != ERROR_NO_MORE_FILES) {
            x->err = e;
            r = -1;
        }
    }
    FindClose(h);
    return r;
}

/* 上级目录建好 */
static int mkparent(gk3w_wefs *x, const wchar_t *p)
{
    wchar_t dir[MAX_PATH * 2], *slash;
    wcscpy(dir, p);
    slash = wcsrchr(dir, L'\\');
    if (!slash || (size_t)(slash - dir) <= x->root_len)
        return 0;
    *slash = 0;
    return gk3w_mkdirs(dir, x->root_len);
}

static int fs_write(void *ctx, const char *rel, const uint8_t *data, size_t len)
{
    gk3w_wefs *x = ctx;
    wchar_t p[MAX_PATH * 2];
    wpath(x, rel, p, MAX_PATH * 2);
    x->err = 0;
    if (mkparent(x, p) || gk3w_write_file_verify(p, data, len)) {
        x->err = GetLastError();
        return -1;
    }
    return 0;
}

static int fs_replace(void *ctx, const char *rel, const uint8_t *data, size_t len)
{
    gk3w_wefs *x = ctx;
    wchar_t p[MAX_PATH * 2];
    wpath(x, rel, p, MAX_PATH * 2);
    x->err = 0;
    if (mkparent(x, p) || gk3w_replace_file_verify(p, data, len)) {
        x->err = GetLastError();
        return -1;
    }
    return 0;
}

static int fs_rename(void *ctx, const char *from, const char *to)
{
    gk3w_wefs *x = ctx;
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    wpath(x, from, a, MAX_PATH * 2);
    wpath(x, to, b, MAX_PATH * 2);
    x->err = 0;
    if (!MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        x->err = GetLastError();
        return -1;
    }
    return 0;
}

static int fs_remove(void *ctx, const char *rel)
{
    gk3w_wefs *x = ctx;
    wchar_t p[MAX_PATH * 2];
    wpath(x, rel, p, MAX_PATH * 2);
    x->err = 0;
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES)
        return 0;
    SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
    if (!DeleteFileW(p)) {
        x->err = GetLastError();
        return not_found(x->err) ? (x->err = 0, 0) : -1;
    }
    return 0;
}

/* 整个目录删掉（不跟随重解析点）；本来就没有不算错 */
static int rm_tree(const wchar_t *dir)
{
    wchar_t pat[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int rc = 0;
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*", dir);
    pat[MAX_PATH * 2 - 1] = 0;
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return not_found(GetLastError()) ? 0 : -1;
    do {
        wchar_t child[MAX_PATH * 2];
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
            continue;
        _snwprintf(child, MAX_PATH * 2, L"%ls\\%ls", dir, fd.cFileName);
        child[MAX_PATH * 2 - 1] = 0;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            if (rm_tree(child))
                rc = -1;
        } else {
            SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
            if (!DeleteFileW(child))
                rc = -1;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!rc && !RemoveDirectoryW(dir))
        rc = -1;
    return rc;
}

static int fs_rmtree(void *ctx, const char *rel)
{
    gk3w_wefs *x = ctx;
    wchar_t p[MAX_PATH * 2];
    wpath(x, rel, p, MAX_PATH * 2);
    x->err = 0;
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES)
        return 0;
    if (rm_tree(p)) {
        x->err = GetLastError();
        return -1;
    }
    return 0;
}

/* 整卷写到介质（删除与改名的目录项、FAT 也在内）：根所在卷的句柄上 FlushFileBuffers。要管理员权限：gk3w 本来就以
 * 管理员身份运行（打开物理磁盘同样要） */
static int fs_flush(void *ctx)
{
    gk3w_wefs *x = ctx;
    wchar_t mp[MAX_PATH], vol[MAX_PATH];
    const wchar_t *brace;
    size_t n;
    HANDLE h;
    x->err = 0;
    if (!wcsncmp(x->root, L"\\\\?\\Volume{", 11) && (brace = wcschr(x->root, L'}')) && (size_t)(brace - x->root) < MAX_PATH - 1) {
        /* ESP：根是 \\?\Volume{…}\ */
        n = (size_t)(brace - x->root) + 1;
        wmemcpy(vol, x->root, n);
        vol[n] = 0;
    } else if (!GetVolumePathNameW(x->root, mp, MAX_PATH) || !GetVolumeNameForVolumeMountPointW(mp, vol, MAX_PATH)) {
        x->err = GetLastError();
        return -1;
    }
    n = wcslen(vol);
    if (n && vol[n - 1] == L'\\')
        vol[n - 1] = 0;   /* 不带结尾的 \ 打开的才是卷本身 */
    h = CreateFileW(vol, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        x->err = GetLastError();
        return -1;
    }
    if (!FlushFileBuffers(h))
        x->err = GetLastError();
    CloseHandle(h);
    return x->err ? -1 : 0;
}

static int64_t fs_free_kib(void *ctx)
{
    gk3w_wefs *x = ctx;
    ULARGE_INTEGER avail;
    if (!GetDiskFreeSpaceExW(x->root, &avail, NULL, NULL)) {
        x->err = GetLastError();
        return -1;
    }
    return (int64_t)(avail.QuadPart / 1024);
}

static int fs_fail(void *ctx, gk3w_touched t, const char *code, const char *rel, const char *human)
{
    gk3w_wefs *x = ctx;
    if (x->esp) {
        gk3w_err_kv(t, code, "file", rel ? rel : "", human, x->err);
    } else {
        wchar_t p[MAX_PATH * 2];
        char u[MAX_PATH * 3];
        wpath(x, rel, p, MAX_PATH * 2);
        gk3w_w2u(p, u, sizeof u);
        gk3w_err_kv(t, code, "file", u, human, x->err);
    }
    return -1;
}

void gk3w_wefs_init(gk3w_wefs *x, const wchar_t *root, int esp)
{
    memset(x, 0, sizeof *x);
    _snwprintf(x->root, MAX_PATH - 1, L"%ls", root);
    x->root[MAX_PATH - 2] = 0;
    x->root_len = wcslen(x->root);
    if (x->root_len && x->root[x->root_len - 1] != L'\\')
        x->root[x->root_len++] = L'\\', x->root[x->root_len] = 0;
    x->esp = esp;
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
    x->fs.flush = fs_flush;
    x->fs.free_kib = fs_free_kib;
    x->fs.fail = fs_fail;
    x->fs.log = gk3w_log;
}

/* ── ESP ── */

int gk3w_esp_has_android_entries(const gk3w_esp *e)
{
    static gk3w_wefs x;
    gk3w_wefs_init(&x, e->root, 1);
    return gk3w_esp_android(&x.fs) != 0;
}

/* ESP 根目录下第一个（按字节序）32 位十六进制的目录名 */
int gk3w_esp_pick_mid(const gk3w_esp *e, char out[33])
{
    wchar_t pat[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int found = 0;
    _snwprintf(pat, MAX_PATH * 2, L"%ls*", e->root);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do {
        char n[MAX_PATH * 3];
        gk3w_w2u(fd.cFileName, n, sizeof n);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && gk3w_is_machine_id(n) && (!found || strcmp(n, out) < 0)) {
            memcpy(out, n, 33);
            found = 1;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

int gk3w_esp_open(gk3w_disk *d, gk3w_esp *e, const PARTITION_INFORMATION_EX **part, gk3w_touched T)
{
    const PARTITION_INFORMATION_EX *esp_part = NULL;
    int n_esp = 0;
    memset(e, 0, sizeof *e);
    for (DWORD i = 0; i < d->lay->PartitionCount; i++) {
        const PARTITION_INFORMATION_EX *p = &d->lay->PartitionEntry[i];
        if (p->PartitionStyle == PARTITION_STYLE_GPT && p->PartitionLength.QuadPart &&
            !memcmp(&p->Gpt.PartitionType, &GK3W_ESP_TYPE, sizeof(GUID))) {
            esp_part = p;
            n_esp++;
        }
    }
    if (n_esp != 1)
        return gk3w_err(T, n_esp ? "esp-ambiguous" : "esp-missing", n_esp ? "this disk has more than one EFI system partition" : "this disk has no EFI system partition", 0), -1;
    {
        /* Android 侧的 sepolicy 只给名叫 esp 或 "EFI system partition" 的分区打 ESP 的标签 */
        wchar_t wn[GK3_GPT_NAME_CHARS + 1];
        char en[GK3_GPT_NAME_CHARS * 3 + 1];
        memcpy(wn, esp_part->Gpt.Name, sizeof esp_part->Gpt.Name);
        wn[GK3_GPT_NAME_CHARS] = 0;
        gk3w_w2u(wn, en, sizeof en);
        if (strcmp(en, "esp") && strcmp(en, "EFI system partition"))
            gk3w_log("warning: the EFI system partition is named '%s', not 'esp' or 'EFI system partition'; slot switching and "
                     "OTA will fail on future enforcing builds. Renaming the partition is harmless (UEFI only looks at the type GUID).", en);
    }
    if (gk3w_find_volume(d->num, (uint64_t)esp_part->StartingOffset.QuadPart, e->root, MAX_PATH))
        return gk3w_err(T, "esp-mount", "cannot find the volume of the EFI system partition; refusing to install a boot chain on an unreadable ESP (disk not touched)", 0), -1;
    e->root_len = wcslen(e->root);
    {
        wchar_t fs[32] = L"", p[MAX_PATH * 2];
        if (!GetVolumeInformationW(e->root, NULL, 0, NULL, NULL, NULL, fs, 32) || _wcsicmp(fs, L"FAT32"))
            return gk3w_err(T, "esp-not-fat", "the EFI system partition is not FAT32 (disk not touched)", GetLastError()), -1;
        _snwprintf(p, MAX_PATH * 2, L"%lsEFI\\Microsoft\\Boot\\bootmgfw.efi", e->root);
        e->windows = gk3w_exists(p);
    }
    *part = esp_part;
    return 0;
}
