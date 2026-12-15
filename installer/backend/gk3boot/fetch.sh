#!/usr/bin/env bash
# 取安装器随带的gk3boot第一级（gk3l / gk3w 的 --gk3boot DIR）：
#
#   bash installer/backend/gk3boot/fetch.sh
#     → installer/backend/build/gk3boot/{gk3boot-stage1.efi,version,commit}
#
# gk3boot的第二级（连同执行端）随ROM放在boot镜像的second段里，安装器只把第一级装为ESP上的EFI/gk3boot/gk3boot.efi。
# 来源与校验按gk3boot.lock：从gaokun3-dev/gk3boot的Release v<version>下载gk3boot-stage1.efi与commit、version两个文件，
# 校验sha256；Release的commit、lock的commit与submodule installer/backend/third_party/gk3boot的HEAD必须相同，安装器编进来的
# libgk3core（检查boot.img里的第二级、写misc）才与装到ESP上的第一级是同一版。另查第一级里的标记
# "gk3boot-stage1 <version> s1abi=<N>"：N是submodule里gk3core.h的GK3_S1_ABI，安装器按这一ABI检查boot.img里的第二级。
# 已取好的文件同样重查。输出目录里只放这三个文件（以前取的第二级gk3boot.efi与执行端fastboot.img删掉，不再打包）。
# lock里有dev=1时是开发值（尚未发布）：不下载，改从环境变量GK3_GK3BOOT_DEV指的目录取gk3boot-stage1.efi，其余校验照做
# （没有Release的commit文件可比）。
# 只用curl、sha256sum、grep、sed、git。
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
LOCK=$HERE/gk3boot.lock
BACKEND=$(cd "$HERE/.." && pwd)
OUT=$BACKEND/build/gk3boot
SUB=$BACKEND/third_party/gk3boot
S1=gk3boot-stage1.efi
URL=https://github.com/gaokun3-dev/gk3boot/releases/download
die() { echo "gk3boot/fetch.sh: $*" >&2; exit 1; }
key() { sed -n "s/^$1=//p" "$LOCK" | head -n 1; }
sha() { sha256sum "$1" | cut -d' ' -f1; }

[ -f "$LOCK" ] || die "missing $LOCK"
VER=$(key version)
COMMIT=$(key commit)
DEV=$(key dev)
# 版本串的规则同libgk3core的gk3_s2_ver_ok（进第一级的标记与androidboot.bootloader）
[[ "$VER" =~ ^[A-Za-z0-9._+-]{1,63}$ ]] && [ "$VER" != . ] && [ "$VER" != .. ] || die "bad version= in the lock: '$VER'"
[[ "$COMMIT" =~ ^[0-9a-f]{40}$ ]] || die "bad commit= in the lock: '$COMMIT'"
[[ "$(key "$S1")" =~ ^[0-9a-f]{64}$ ]] || die "bad $S1= in the lock"
HEAD=$(git -C "$SUB" rev-parse HEAD 2>/dev/null) || die "the submodule $SUB is missing; run git submodule update --init"
[ "$HEAD" = "$COMMIT" ] || die "the submodule is at $HEAD but the lock pins gk3boot $COMMIT: move both to the same commit"
ABI=$(sed -n 's/^#define GK3_S1_ABI[[:space:]]*\([0-9][0-9]*\)u.*/\1/p' "$SUB/core/include/gk3core.h")
[ -n "$ABI" ] || die "no GK3_S1_ABI in $SUB/core/include/gk3core.h"

TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT

marker() {
    local f=$1/$S1 re
    [ "$(head -c 2 "$f")" = MZ ] || die "$S1 is not a PE file"
    # 版本串里的“.”与“+”按字面认；标记之后不能还是数字（s1abi=2不能认成s1abi=20）
    re=$(printf '%s' "$VER" | sed 's/[.+]/\\&/g')
    LC_ALL=C grep -qaE "gk3boot-stage1 $re s1abi=$ABI([^0-9]|\$)" "$f" ||
        die "$S1 does not carry the marker 'gk3boot-stage1 $VER s1abi=$ABI' (another version, or a first stage of another ABI)"
}

# 三个文件都在、都对，没有别的：不重取
have_all() {
    [ -f "$OUT/$S1" ] && [ "$(sha "$OUT/$S1")" = "$(key "$S1")" ] &&
        [ "$(cat "$OUT/version" 2>/dev/null)" = "$VER" ] && [ "$(cat "$OUT/commit" 2>/dev/null)" = "$COMMIT" ] &&
        [ "$(ls -A "$OUT" | LC_ALL=C sort | tr '\n' ' ')" = "commit $S1 version " ]
}
if have_all; then
    marker "$OUT"
    echo "OK (already there): $OUT (gk3boot $VER)"; exit 0
fi

if [ "$DEV" = 1 ]; then
    SRC=${GK3_GK3BOOT_DEV:-}
    [ -n "$SRC" ] || die "the lock holds development values (dev=1, gk3boot $VER is not released): set GK3_GK3BOOT_DEV to a directory with $S1"
    [ -f "$SRC/$S1" ] || die "missing $SRC/$S1"
    cp "$SRC/$S1" "$TMP/$S1"
    echo "gk3boot/fetch.sh: development values: taking $S1 from $SRC" >&2
else
    for f in "$S1" version commit; do
        curl -fsSL --retry 3 --max-time 300 -o "$TMP/$f" "$URL/v$VER/$f" || die "cannot download $URL/v$VER/$f"
    done
    [ "$(tr -d '\r\n' < "$TMP/version")" = "$VER" ] || die "the release v$VER says version '$(head -c 80 "$TMP/version")'"
    [ "$(tr -d '\r\n' < "$TMP/commit")" = "$COMMIT" ] || die "the release v$VER was built from '$(head -c 80 "$TMP/commit")', not $COMMIT"
fi
[ "$(sha "$TMP/$S1")" = "$(key "$S1")" ] || die "$S1 has an unexpected sha256 ($(sha "$TMP/$S1"))"
marker "$TMP"
printf '%s\n' "$VER" > "$TMP/version"
printf '%s\n' "$COMMIT" > "$TMP/commit"
rm -rf "$OUT.new"
mkdir -p "$OUT.new"
cp "$TMP/$S1" "$TMP/version" "$TMP/commit" "$OUT.new/"
rm -rf "$OUT"
mv "$OUT.new" "$OUT"
echo "OK: $OUT (gk3boot $VER, commit ${COMMIT:0:12})"
