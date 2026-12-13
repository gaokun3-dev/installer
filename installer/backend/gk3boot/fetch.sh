#!/usr/bin/env bash
# 取安装器随带的gk3boot（gk3l / gk3w 的 --gk3boot DIR）：
#
#   bash installer/backend/gk3boot/fetch.sh
#     → installer/backend/build/gk3boot/{gk3boot.efi,gk3boot-stage1.efi,fastboot.img,version,commit}
#
# 来源与校验按gk3boot.lock：从gaokun3-dev/gk3boot的Release v<version>下载三份二进制与commit、version两个文件，
# 逐个校验sha256；Release的commit、lock的commit与submodule installer/backend/third_party/gk3boot的HEAD必须相同，
# 安装器写进misc的GK3记录（libgk3core）才与装到ESP上的两级程序是同一版格式。另查三份二进制里的标记：第二级
# "gk3boot-<version>"，以及认得第一级的"gk3.s1abi="与"androidboot.gk3boot.s1"（只有前一个的是还不认第一级交来的键的
# 早期开发版本，见src/espinst.c的s2_knows_s1）；第一级"gk3boot-stage1 <version>"；执行端（gzip压缩的cpio）解开后
# 要有"--clear-oneshot"：没有的是v0.3.0（只认带直连条目*-android-<x>.conf的ESP，在新布局上fastboot set_active
# 被拒、flash boot_x报FAIL）或早期的两级开发版本（关机前不撤销第二级预置的LoaderEntryOneShot）。已取好的文件同样重查这些标记：lock钉的若就是旧执行端，以前
# 取好的也不放行。
# lock里有dev=1时是开发值（尚未发布）：不下载，改从环境变量GK3_GK3BOOT_DEV指的目录取三份二进制，其余校验照做
# （没有Release的commit文件可比）。
# 只用curl、sha256sum、gzip、grep、git。
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
LOCK=$HERE/gk3boot.lock
BACKEND=$(cd "$HERE/.." && pwd)
OUT=$BACKEND/build/gk3boot
SUB=$BACKEND/third_party/gk3boot
BINS=(gk3boot.efi gk3boot-stage1.efi fastboot.img)
URL=https://github.com/gaokun3-dev/gk3boot/releases/download
die() { echo "gk3boot/fetch.sh: $*" >&2; exit 1; }
key() { sed -n "s/^$1=//p" "$LOCK" | head -n 1; }
sha() { sha256sum "$1" | cut -d' ' -f1; }

[ -f "$LOCK" ] || die "missing $LOCK"
VER=$(key version)
COMMIT=$(key commit)
DEV=$(key dev)
# 版本串就是ESP上的版本目录名：规则同libgk3core的gk3_s2_ver_ok
[[ "$VER" =~ ^[A-Za-z0-9._+-]{1,63}$ ]] && [ "$VER" != . ] && [ "$VER" != .. ] || die "bad version= in the lock: '$VER'"
[[ "$COMMIT" =~ ^[0-9a-f]{40}$ ]] || die "bad commit= in the lock: '$COMMIT'"
for f in "${BINS[@]}"; do
    [[ "$(key "$f")" =~ ^[0-9a-f]{64}$ ]] || die "bad $f= in the lock"
done
HEAD=$(git -C "$SUB" rev-parse HEAD 2>/dev/null) || die "the submodule $SUB is missing; run git submodule update --init"
[ "$HEAD" = "$COMMIT" ] || die "the submodule is at $HEAD but the lock pins gk3boot $COMMIT: move both to the same commit"

TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT

markers() {
    local d=$1
    LC_ALL=C grep -qaF "gk3boot-$VER" "$d/gk3boot.efi" || die "gk3boot.efi does not carry the version gk3boot-$VER"
    LC_ALL=C grep -qaF "gk3.s1abi=" "$d/gk3boot.efi" || die "gk3boot.efi does not know the first stage (no gk3.s1abi=)"
    LC_ALL=C grep -qaF "androidboot.gk3boot.s1" "$d/gk3boot.efi" ||
        die "gk3boot.efi does not pass androidboot.gk3boot.s1 to Android (a second stage from before it knew the first stage)"
    LC_ALL=C grep -qaF "gk3boot-stage1 $VER" "$d/gk3boot-stage1.efi" || die "gk3boot-stage1.efi does not carry the marker 'gk3boot-stage1 $VER'"
    # 先解到文件再查：管道里grep -q提前退出，pipefail下gzip的SIGPIPE会让找到了也算失败
    gzip -dc "$d/fastboot.img" > "$TMP/fastboot.cpio" || die "fastboot.img is not a gzip-compressed initramfs"
    LC_ALL=C grep -qaF -e "--clear-oneshot" "$TMP/fastboot.cpio" ||
        die "fastboot.img has no --clear-oneshot: it is v0.3.0 (refuses fastboot set_active and fails flash boot_x on the two-stage layout) or an early two-stage build (leaves the second stage's LoaderEntryOneShot behind)"
}

# 三份二进制与两个文本文件都在、都对：不重取
have_all() {
    local f
    for f in "${BINS[@]}"; do
        [ -f "$OUT/$f" ] && [ "$(sha "$OUT/$f")" = "$(key "$f")" ] || return 1
    done
    [ "$(cat "$OUT/version" 2>/dev/null)" = "$VER" ] && [ "$(cat "$OUT/commit" 2>/dev/null)" = "$COMMIT" ]
}
if have_all; then
    markers "$OUT"
    echo "OK (already there): $OUT (gk3boot $VER)"; exit 0
fi

if [ "$DEV" = 1 ]; then
    SRC=${GK3_GK3BOOT_DEV:-}
    [ -n "$SRC" ] || die "the lock holds development values (dev=1, gk3boot $VER is not released): set GK3_GK3BOOT_DEV to a directory with ${BINS[*]}"
    for f in "${BINS[@]}"; do
        [ -f "$SRC/$f" ] || die "missing $SRC/$f"
        cp "$SRC/$f" "$TMP/$f"
    done
    echo "gk3boot/fetch.sh: development values: taking the files from $SRC" >&2
else
    for f in "${BINS[@]}" version commit; do
        curl -fsSL --retry 3 --max-time 300 -o "$TMP/$f" "$URL/v$VER/$f" || die "cannot download $URL/v$VER/$f"
    done
    [ "$(tr -d '\r\n' < "$TMP/version")" = "$VER" ] || die "the release v$VER says version '$(head -c 80 "$TMP/version")'"
    [ "$(tr -d '\r\n' < "$TMP/commit")" = "$COMMIT" ] || die "the release v$VER was built from '$(head -c 80 "$TMP/commit")', not $COMMIT"
fi
for f in "${BINS[@]}"; do
    [ "$(sha "$TMP/$f")" = "$(key "$f")" ] || die "$f has an unexpected sha256 ($(sha "$TMP/$f"))"
done
markers "$TMP"
printf '%s\n' "$VER" > "$TMP/version"
printf '%s\n' "$COMMIT" > "$TMP/commit"
mkdir -p "$OUT"
for f in "${BINS[@]}" version commit; do
    cp "$TMP/$f" "$OUT/$f.tmp" && mv "$OUT/$f.tmp" "$OUT/$f"
done
echo "OK: $OUT (gk3boot $VER, commit ${COMMIT:0:12})"
